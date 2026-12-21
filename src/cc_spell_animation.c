#ifdef FE8_GAME_CERULEAN

#include "global.h"
#include "anime.h"
#include "bmlib.h"
#include "efxmagic.h"
#include "ekrbattle.h"
#include "hardware.h"
#include "ctc.h"
#include "constants/video-banim.h"

struct CcSpellAssets {
    u32 commands;
    u32 frontOam[2];
    u32 backOam[2];
};

struct CcSpellFrame {
    u32 command;
    u32 objTiles;
    u32 backOamOffset;
    u32 frontOamOffset;
    u32 bgTiles;
    u32 objPalette;
    u32 bgPalette;
    u32 bgMap;
};

struct CcSpellProc {
    PROC_HEADER;
    struct Anim *caster;
    struct Anim *front;
    struct Anim *back;
    const u32 *next;
    u16 ticks;
    bool miss;
    bool impact;
    bool scanlineScroll;
};

extern const struct CcSpellAssets cc_custom_spell_anim_assets[];

static void CcSpellHBlank(void)
{
    if (!(REG_DISPSTAT & 1))
        REG_BG1VOFS = -(REG_VCOUNT / 2);
}

static void CcSpellImpact(struct CcSpellProc *proc, bool drain)
{
    if (proc->impact)
        return;

    proc->impact = true;
    struct Anim *target = GetAnimAnotherSide(proc->caster);
    if (!target)
        return;

    target->state3 |= ANIM_BIT3_TAKE_BACK_ENABLE | ANIM_BIT3_HIT_EFFECT_APPLIED;
    if (drain)
        StartBattleAnimResireHitEffects(target, proc->miss);
    else
        StartBattleAnimHitEffectsDefault(target, proc->miss);
}

static void CcSpellCleanup(struct CcSpellProc *proc)
{
    if (proc->front)
        AnimDelete(proc->front);
    if (proc->back)
        AnimDelete(proc->back);
    if (proc->scanlineScroll)
        SetSecondaryHBlankHandler(NULL);
    SpellFx_ClearBG1();
    SpellFx_ClearBG1Position();
    SetDispEnable(1, 1, 1, 1, 1);
    SetDefaultColorEffects();
    SpellFx_Finish();
    RegisterEfxSpellCastEnd();
}

static void CcSpellFinish(struct CcSpellProc *proc)
{
    CcSpellImpact(proc, false);
    Proc_Break(proc);
}

static void CcLoadSpellFrame(struct CcSpellProc *proc, const struct CcSpellFrame *frame)
{
    if (proc->front)
        proc->front->pSpriteData = (const u8 *)proc->front->pSpriteDataPool + frame->frontOamOffset;
    if (proc->back)
        proc->back->pSpriteData = (const u8 *)proc->back->pSpriteDataPool + frame->backOamOffset;

    if (frame->objTiles)
        SpellFx_RegisterObjGfx(GBA_GET(const u16 *, frame->objTiles), 0x1000);
    if (frame->bgTiles)
        SpellFx_RegisterBgGfx(GBA_GET(const u16 *, frame->bgTiles), 0x2000);
    if (frame->objPalette)
        SpellFx_RegisterObjPal(GBA_GET(const u16 *, frame->objPalette), 0x20);
    if (frame->bgPalette)
        SpellFx_RegisterBgPal(GBA_GET(const u16 *, frame->bgPalette), 0x20);
    if (frame->bgMap) {
        const u16 *map = GBA_GET(const u16 *, frame->bgMap);
        SpellFx_WriteBgMap(proc->caster, map, map);
    } else {
        SpellFx_ClearBG1();
    }
}

static void CcSpellLoop(struct CcSpellProc *proc)
{
    if (proc->ticks && --proc->ticks)
        return;

    if (!proc->next) {
        CcSpellFinish(proc);
        return;
    }

    u32 command = *proc->next++;
    if (command >> 24 == 0x86) {
        const struct CcSpellFrame *frame = (const void *)(proc->next - 1);
        proc->next += sizeof(*frame) / sizeof(u32) - 1;
        proc->ticks = command & 0xFFFF;
        CcLoadSpellFrame(proc, frame);
        return;
    }
    if (command == 0x80000100)
        return; // End of the frames that play only on a hit.
    if (command >> 24 != 0x85) {
        CcSpellFinish(proc);
        return;
    }

    struct Anim *target = GetAnimAnotherSide(proc->caster);
    int parameter = command >> 8 & 0xFFFF;
    switch (command & 0xFF) {
    case 0x08:
    case 0x1A:
        CcSpellImpact(proc, (command & 0xFF) == 0x08);
        if (proc->miss) {
            // Skip the hit-only sequence, walking whole frame records so
            // asset pointers cannot be interpreted as commands.
            while (*proc->next != 0x80000100 && *proc->next != 0x80000000)
                proc->next += *proc->next >> 24 == 0x86 ? sizeof(struct CcSpellFrame) / sizeof(u32) : 1;
            if (*proc->next == 0x80000100)
                ++proc->next;
        }
        break;
    case 0x1F:
        if (!proc->miss && target)
            EfxPlayHittedSFX(target);
        break;
    case 0x29:
        SetWin0Layers(1, 1, 1, 1, 1);
        gLCDControlBuffer.wincnt.win0_enableBlend = 1;
        SetBlendTargetA(0, 1, 0, 0, 0);
        SetBlendTargetB(0, 0, 1, 1, 1);
        gLCDControlBuffer.bldcnt.target2_bd_on = 1;
        SetBlendAlpha(parameter >> 8, parameter & 0xFF);
        break;
    case 0x2A:
        SetDispEnable(1, 1, parameter >> 8 != 0, parameter >> 8 != 0, 1);
        break;
    case 0x40:
        NewEfxFarAttackWithDistance(proc->caster, -1);
        break;
    case 0x48:
        if (target)
            PlaySFX(parameter, 0x80, target->xPosition, 2);
        break;
    case 0x53:
        proc->scanlineScroll = parameter != 0;
        SetSecondaryHBlankHandler(proc->scanlineScroll ? CcSpellHBlank : NULL);
        break;
    default:
        // The other CC commands in this range share the ordinary AIS
        // sound, shake, and layer effects of the caster's script.
        if ((command & 0xFF) > 0x13 && proc->caster->commandQueueSize < ARRAY_COUNT(proc->caster->commandQueue)) {
            proc->caster->commandQueue[proc->caster->commandQueueSize++] = command;
            proc->caster->state2 |= ANIM_BIT2_COMMAND;
        }
        break;
    }
}

static const struct ProcCmd sCcSpellProc[] = {
    PROC_SET_END_CB(CcSpellCleanup),
    PROC_REPEAT(CcSpellLoop),
    PROC_END,
};

static struct Anim *CcCreateSpellLayer(struct Anim *caster, u32 oam, int priority, int layer)
{
    struct Anim *anim = AnimCreate(NULL, priority);
    if (anim) {
        anim->state |= ANIM_BIT_FROZEN;
        anim->xPosition = GetAnimPosition(caster) == EKR_POS_L ? 0x44 : 0xAC;
        anim->yPosition = caster->yPosition;
        anim->oam2Base = OAM2_PAL(OBJPAL_BANIM_SPELL_OBJ) | OAM2_LAYER(layer) |
                         OAM2_CHR(VRAMOFF_BANIM_SPELL_OBJ / 0x20);
        anim->pSpriteDataPool = GBA_GET(const void *, oam);
        anim->pSpriteData = NULL;
    }
    return anim;
}

void CcStartCustomSpellAnimation(struct Anim *anim, int index)
{
    SpellFx_Begin();
    SpellFx_ClearBG1Position();
    NewEfxSpellCast();

    struct CcSpellProc *proc = Proc_Start(sCcSpellProc, PROC_TREE_3);
    proc->caster = anim;
    proc->next = NULL;
    proc->front = NULL;
    proc->back = NULL;
    proc->ticks = 0;
    proc->miss = CheckRoundMiss(GetAnimRoundTypeAnotherSide(anim));
    proc->impact = false;
    proc->scanlineScroll = false;

    if (index >= 72 && index <= 107) {
        const struct CcSpellAssets *assets = &cc_custom_spell_anim_assets[index];
        int targetSide = GetAnimPosition(anim) ^ 1;
        proc->next = GBA_GET(const u32 *, assets->commands);
        proc->front = CcCreateSpellLayer(anim, assets->frontOam[targetSide], 0xFF, 2);
        proc->back = CcCreateSpellLayer(anim, assets->backOam[targetSide], 0x38, 1);
    }
}

#endif

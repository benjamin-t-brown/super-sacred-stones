#include "global.h"
#include "proc.h"
#include "hardware.h"
#include "ekrbattle.h"
#include "efxbattle.h"
#ifdef FE8_GAME_CERULEAN
#include "bmbattle.h"
#include "cc_skills.h"
#endif

static inline void EfxSkillSetAnimState(struct Anim *anim)
{
    struct Anim *anim1, *anim2;

    anim1 = gAnims[GetAnimPosition(anim) * 2];
    anim2 = gAnims[GetAnimPosition(anim) * 2 + 1];

    anim->state3 |= ANIM_BIT3_BLOCKING;
    anim->state |= ANIM_BIT_FROZEN;

    anim1->state3 |= ANIM_BIT3_BLOCKING;
    anim1->state |= ANIM_BIT_FROZEN;

    anim2->state3 |= ANIM_BIT3_BLOCKING;
    anim2->state |= ANIM_BIT_FROZEN;
}

static inline void EfxSkillResetAnimState(struct Anim *anim)
{
    struct Anim *anim1, *anim2;

    anim1 = gAnims[GetAnimPosition(anim) * 2];
    anim2 = gAnims[GetAnimPosition(anim) * 2 + 1];

    anim->state3 |= ANIM_BIT3_BLOCKEND;
    anim->state &= ~ANIM_BIT_FROZEN;

    anim1->state3 |= ANIM_BIT3_BLOCKEND;
    anim1->state &= ~ANIM_BIT_FROZEN;

    anim2->state3 |= ANIM_BIT3_BLOCKEND;
    anim2->state &= ~ANIM_BIT_FROZEN;
}

struct ProcCmd ProcScr_efxSkillType01BG[] = {
    PROC_NAME("efxSkillType01BG"),
    PROC_REPEAT(EfxSkillType01BGMain),
    PROC_END
};

const u16 FrameLut_EfxSkill[] = {
    /* FrameIndex   Duration */
    0,              2,
    1,              2,
    2,              2,
    3,              2,
    4,              2,
    5,              2,
    6,              2,
    7,              2,
    8,              2,
    9,              2,
    10,             2,
    11,             2,
    12,             2,
    13,             2,
    14,             2,
    15,             2,
    -1,
};

CONST_DATA u16 *TsaLut_EfxSkill[] = {
    Tsa_EfxSkill1,
    Tsa_EfxSkill2,
    Tsa_EfxSkill3,
    Tsa_EfxSkill4,
    Tsa_EfxSkill5,
    Tsa_EfxSkill6,
    Tsa_EfxSkill7,
    Tsa_EfxSkill8,
    Tsa_EfxSkill9,
    Tsa_EfxSkillA,
    Tsa_EfxSkillB,
    Tsa_EfxSkillC,
    Tsa_EfxSkillD,
    Tsa_EfxSkillE,
    Tsa_EfxSkillF,
    Tsa_EfxSkill10
};

CONST_DATA u16 *ImgLut_EfxSkill[] = {
    Img_EfxSkill1,
    Img_EfxSkill2,
    Img_EfxSkill3,
    Img_EfxSkill4,
    Img_EfxSkill5,
    Img_EfxSkill6,
    Img_EfxSkill7,
    Img_EfxSkill8,
    Img_EfxSkill9,
    Img_EfxSkillA,
    Img_EfxSkillB,
    Img_EfxSkillC,
    Img_EfxSkillD,
    Img_EfxSkillE,
    Img_EfxSkillF,
    Img_EfxSkill10
};

CONST_DATA u16 *PalLut_EfxSkill[] = {
    Pal_EfxSkill1,
    Pal_EfxSkill2,
    Pal_EfxSkill3,
    Pal_EfxSkill4,
    Pal_EfxSkill5,
    Pal_EfxSkill6,
    Pal_EfxSkill7,
    Pal_EfxSkill8,
    Pal_EfxSkill9,
    Pal_EfxSkillA,
    Pal_EfxSkillB,
    Pal_EfxSkillC,
    Pal_EfxSkillD,
    Pal_EfxSkillE,
    Pal_EfxSkillF,
    Pal_EfxSkill10
};

void NewEfxSkillType01BG(struct Anim *anim)
{
    struct ProcEfxSkill *proc;
    proc = Proc_Start(ProcScr_efxSkillType01BG, PROC_TREE_3);

    proc->anim = anim;
    proc->timer = 0;
    proc->frame = 0;

    proc->time_lut = FrameLut_EfxSkill;
    proc->tsa_lut = TsaLut_EfxSkill;
    proc->tsa_cur = TsaLut_EfxSkill;
    proc->img_lut = ImgLut_EfxSkill;
    proc->pal_lut = PalLut_EfxSkill;

    SpellFx_SetSomeColorEffect();

    if (gEkrDistanceType != EKR_DISTANCE_CLOSE) {
        if (GetAnimPosition(proc->anim) == EKR_POS_L)
            BG_SetPosition(BG_1, 0x18, 0);
        else
            BG_SetPosition(BG_1, 0xE8, 0);
    }

    EfxSkillSetAnimState(proc->anim);
    EfxSkillSetAnimState(GetAnimAnotherSide(proc->anim));

    PlaySFX(0x3D1, 0x100, proc->anim->xPosition, 1);
}

void EfxSkillType01BGMain(struct ProcEfxSkill *proc)
{
    u8 i;
    int ret;

    ret = EfxAdvanceFrameLut((void *)&proc->timer, (void *)&proc->frame, proc->time_lut);

    if (ret >= 0) {
        u16 **tsa = proc->tsa_lut;
        u16 **tsa_ = proc->tsa_cur;
        u16 **img = proc->img_lut;
        u16 **pal = proc->pal_lut;

        SpellFx_WriteBgMap(proc->anim, tsa[ret], tsa_[ret]);
        SpellFx_RegisterBgGfx(img[ret], 0x2000);
        SpellFx_RegisterBgPal(pal[ret], 0x20);

        for (i = 0; i < 0x14; i++) {
            gBG1TilemapBuffer[0x20 * i + 0x1E] = gBG1TilemapBuffer[0];
            gBG1TilemapBuffer[0x20 * i + 0x1F] = gBG1TilemapBuffer[0];
        }

        SpellFx_SetSomeColorEffect();
        return;
    }

    if (ret != -1)
        return;

    SpellFx_ClearBG1();
    SetDefaultColorEffects_();

    EfxSkillResetAnimState(proc->anim);
    EfxSkillResetAnimState(GetAnimAnotherSide(proc->anim));

    Proc_Break(proc);
}

CONST_DATA struct ProcCmd ProcScr_efxSkillCommonBG[] = {
    PROC_NAME("efxSkillCommonBG"),
    PROC_REPEAT(sub_806E6E0),
    PROC_REPEAT(sub_806E868),
    PROC_REPEAT(sub_806E610),
    PROC_REPEAT(sub_806E638),
    PROC_REPEAT(sub_806E8A4),
    PROC_REPEAT(sub_806E79C),
    PROC_END
};

void NewEfxSkillCommonBG(struct Anim *anim, u8 debuff)
{
    struct ProcEfxSkill *proc;
    proc = Proc_Start(ProcScr_efxSkillCommonBG, PROC_TREE_3);

    proc->anim = anim;
    proc->timer = 0;
    proc->frame = 0;
    proc->caught_debuff = debuff;

    proc->time_lut = FrameLut_EfxSkill;
    proc->tsa_lut = TsaLut_EfxSkill;
    proc->tsa_cur = TsaLut_EfxSkill;
    proc->img_lut = ImgLut_EfxSkill;
    proc->pal_lut = PalLut_EfxSkill;

    SpellFx_SetSomeColorEffect();

    anim = GetAnimAnotherSide(proc->anim);
    if (gEkrDistanceType != EKR_DISTANCE_CLOSE) {
        if (GetAnimPosition(anim) == EKR_POS_L)
            BG_SetPosition(BG_1, 0x18, 0);
        else
            BG_SetPosition(BG_1, 0xE8, 0);
    }
}

void sub_806E610(struct ProcEfxSkill *proc)
{
    PlaySFX(0x3D1, 0x100, proc->anim->xPosition, 1);
    Proc_Break(proc);
}

void sub_806E638(struct ProcEfxSkill *proc)
{
    u8 i;
    int ret;
    struct Anim *anim = GetAnimAnotherSide(proc->anim);
    ret = EfxAdvanceFrameLut((void *)&proc->timer, (void *)&proc->frame, proc->time_lut);

    if (ret >= 0) {
        u16 **tsa = proc->tsa_lut;
        u16 **tsa_ = proc->tsa_cur;
        u16 **img = proc->img_lut;
        u16 **pal = proc->pal_lut;

        SpellFx_WriteBgMap(anim, tsa[ret], tsa_[ret]);
        SpellFx_RegisterBgGfx(img[ret], 0x2000);
        SpellFx_RegisterBgPal(pal[ret], 0x20);

        for (i = 0; i < 0x14; i++) {
            gBG1TilemapBuffer[0x20 * i + 0x1E] = gBG1TilemapBuffer[0];
            gBG1TilemapBuffer[0x20 * i + 0x1F] = gBG1TilemapBuffer[0];
        }

        return;
    }

    if (ret != -1)
        return;

    if (proc->caught_debuff == 1)
        SetUnitEfxDebuff(anim, UNIT_STATUS_12);

    SpellFx_ClearBG1();
    SetDefaultColorEffects_();
    Proc_Break(proc);
}

void sub_806E6E0(struct ProcEfxSkill *proc)
{
    EfxSkillSetAnimState(proc->anim);
    EfxSkillSetAnimState(GetAnimAnotherSide(proc->anim));
    Proc_Break(proc);
}

void sub_806E79C(struct ProcEfxSkill *proc)
{
    EfxSkillResetAnimState(proc->anim);
    EfxSkillResetAnimState(GetAnimAnotherSide(proc->anim));
    Proc_Break(proc);
}

void sub_806E868(struct ProcEfxSkill *proc)
{
    int val = EfxGetCamMovDuration();

    if (++proc->timer == 1) {
        NewEfxFarAttackWithDistance(proc->anim, -1);
        return;
    }

    if (proc->timer == (val + 0xA))
        Proc_Break(proc);
}

void sub_806E8A4(struct ProcEfxSkill *proc)
{
    struct Anim *anim = GetAnimAnotherSide(proc->anim);
    int val = EfxGetCamMovDuration();

    if (++proc->timer == 1) {
        NewEfxFarAttackWithDistance(anim, -1);
        return;
    }

    if (proc->timer == (val + 0xA)) {
        anim->state3 |= ANIM_BIT3_BLOCKEND;
        Proc_Break(proc);
    }
}

#ifdef FE8_GAME_CERULEAN

/*
 * In-battle skill popups. C07 hooks 0x08059064 -> 0x08B52C15 (attacker) and
 * 0x08B52C95 (defender) look up the hit's skill id in the table at 0x08B49AB4.
 * Each entry is a routine that starts one of the two vanilla skill procs with
 * its own frame/TSA/image/palette lists; the lists below are its literals.
 */
#define CC_SKILL_POPUP_TABLE 0x08B49AB4u
#define CC_SKILL_POPUP_FRAMES 64

struct CcSkillPopup {
    u32 routine;
    u32 time, tsa, img, pal;
    u8 defender; /* uses efxSkillCommonBG instead of efxSkillType01BG */
};

static const struct CcSkillPopup sCcSkillPopups[] = {
    { 0x08B54300, 0x08B54464, 0x08B54474, 0x08B54480, 0x08B5448C, 0 },
    { 0x08B54F20, 0x08B55084, 0x08B55094, 0x08B550A0, 0x08B550AC, 0 },
    { 0x08B5599C, 0x08B55B00, 0x08B55B10, 0x08B55B1C, 0x08B55B28, 0 },
    { 0x08B56650, 0x08B567B4, 0x08B567C4, 0x08B567D0, 0x08B567DC, 0 },
    { 0x08B57244, 0x08B573A8, 0x08B573B8, 0x08B573C4, 0x08B573D0, 0 },
    { 0x08B57DE8, 0x08B57F4C, 0x08B57F5C, 0x08B57F68, 0x08B57F74, 0 },
    { 0x08B588A8, 0x08B58958, 0x08B58968, 0x08B58974, 0x08B58980, 1 },
    { 0x08B59464, 0x08B59514, 0x08B59524, 0x08B59530, 0x08B5953C, 1 },
    { 0x08B59FE0, 0x08B5A144, 0x08B5A154, 0x08B5A160, 0x08B5A16C, 0 },
    { 0x09982608, 0x09982334, 0x099823EC, 0x099824A0, 0x09982554, 0 },
    { 0x0998993C, 0x08B53600, 0x08B5364C, 0x08B53694, 0x099898F4, 0 },
};

/* The ROM lists hold GBA pointers; keep translated copies for the proc. */
static u16 *sCcPopupTsa[CC_SKILL_POPUP_FRAMES];
static u16 *sCcPopupImg[CC_SKILL_POPUP_FRAMES];
static u16 *sCcPopupPal[CC_SKILL_POPUP_FRAMES];

static const struct CcSkillPopup *CcFindSkillPopup(struct Anim *anim)
{
    const u32 *table = GBA_GET(const u32 *, CC_SKILL_POPUP_TABLE);
    u32 routine = table[CcGetHitSkill(anim->nextRoundId - 1)];
    unsigned i;

    for (i = 0; i < ARRAY_COUNT(sCcSkillPopups); i++)
        if (sCcSkillPopups[i].routine == routine)
            return &sCcSkillPopups[i];
    return NULL;
}

static void CcSetSkillPopupGfx(struct ProcEfxSkill *proc, const struct CcSkillPopup *popup)
{
    const u16 *time = GBA_GET(const u16 *, popup->time);
    const u32 *tsa = GBA_GET(const u32 *, popup->tsa);
    const u32 *img = GBA_GET(const u32 *, popup->img);
    const u32 *pal = GBA_GET(const u32 *, popup->pal);
    int i, count = 0;

    /* (frame, duration) pairs ended by -1 */
    for (i = 0; time[i] != 0xFFFF; i += 2)
        if (time[i] < CC_SKILL_POPUP_FRAMES && time[i] >= count)
            count = time[i] + 1;

    for (i = 0; i < count; i++) {
        sCcPopupTsa[i] = GBA_GET(u16 *, tsa[i]);
        sCcPopupImg[i] = GBA_GET(u16 *, img[i]);
        sCcPopupPal[i] = GBA_GET(u16 *, pal[i]);
    }

    proc->time_lut = time;
    proc->tsa_lut = sCcPopupTsa;
    proc->tsa_cur = sCcPopupTsa;
    proc->img_lut = sCcPopupImg;
    proc->pal_lut = sCcPopupPal;
}

void CcNewEfxSkillAttack(struct Anim *anim)
{
    const struct CcSkillPopup *popup = CcFindSkillPopup(anim);

    if (popup && popup->defender) {
        NewEfxSkillCommonBG(anim, 0);
        CcSetSkillPopupGfx(Proc_Find(ProcScr_efxSkillCommonBG), popup);
        return;
    }
    NewEfxSkillType01BG(anim);
    if (popup)
        CcSetSkillPopupGfx(Proc_Find(ProcScr_efxSkillType01BG), popup);
}

void CcNewEfxSkillDefend(struct Anim *anim)
{
    const struct CcSkillPopup *popup = CcFindSkillPopup(anim);

    if (popup && !popup->defender) {
        NewEfxSkillType01BG(anim);
        CcSetSkillPopupGfx(Proc_Find(ProcScr_efxSkillType01BG), popup);
        return;
    }
    /* Great Shield's status effect belongs to the vanilla popup only. */
    NewEfxSkillCommonBG(anim, popup ? 0 : 1);
    if (popup)
        CcSetSkillPopupGfx(Proc_Find(ProcScr_efxSkillCommonBG), popup);
}
#endif

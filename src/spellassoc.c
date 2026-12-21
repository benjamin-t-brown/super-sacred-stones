#include "global.h"
#include "bmitem.h"
#include "spellassoc.h"

#ifdef FE8_GAME_CERULEAN
#include "mapanim.h"

extern const u8 cc_table_item_spell_associations[];

// ROM Proc commands contain Thumb callbacks and 32-bit pointers. Match their
// script identity to a native script, even when CC assigns it to a new item.
static struct ProcCmd *CcMapSpellScript(u32 address)
{
    switch (address) {
    case 0x089A489C: return (struct ProcCmd *)ProcScr_SpellAssocLatona;
    case 0x089A495C: return (struct ProcCmd *)ProcScr_SpellAssocPureWater;
    case 0x089A49A4: return (struct ProcCmd *)ProcScr_SpellAssocElixir;
    case 0x089A49FC: return (struct ProcCmd *)ProcScr_SpellAssocVulenrary;
    case 0x089A4A54: return (struct ProcCmd *)ProcScr_SpellAssocHeal;
    case 0x089A4ABC: return (struct ProcCmd *)ProcScr_SpellAssocMend;
    case 0x089A4B24: return (struct ProcCmd *)ProcScr_SpellAssocRecover;
    case 0x089A4B8C: return (struct ProcCmd *)ProcScr_SpellAssocPhysic;
    case 0x089A4BF4: return (struct ProcCmd *)ProcScr_SpellAssocAntitoxin;
    case 0x089A4CC4: return (struct ProcCmd *)ProcScr_SpellAssocBerserk;
    case 0x089A4D64: return (struct ProcCmd *)ProcScr_SpellAssocSleep;
    case 0x089A4E04: return (struct ProcCmd *)ProcScr_SpellAssocMonsterStone;
    case 0x089A4EA4: return (struct ProcCmd *)ProcScr_SpellAssocSilence;
    case 0x089A5214: return (struct ProcCmd *)ProcScr_SpellAssocWarp;
    default: return NULL;
    }
}
#endif

struct SpellAssoc *GetSpellAssocStructPtr(u16 item)
{
#ifdef FE8_GAME_CERULEAN
    static struct SpellAssoc associations[256];
    u16 iid = GetItemIndex(item);
    const u8 *row = cc_table_item_spell_associations;

    for (int index = 0; ; ++index, row += 0x10) {
        u16 id = row[0] | row[1] << 8;
        if (id == iid || id == 0xFFFF) {
            u32 script = (u32)row[8] | (u32)row[9] << 8 |
                         (u32)row[10] << 16 | (u32)row[11] << 24;
            associations[index] = (struct SpellAssoc){
                .item = id,
                .count = row[2],
                .efx = row[4] | row[5] << 8,
                .pcmd_manim = CcMapSpellScript(script),
                .stat = row[12],
                .facing = row[13],
                .flash_color = row[14],
            };
            return &associations[index];
        }
    }
#else
    struct SpellAssoc *it = gSpellAssocData;
    u16 iid = GetItemIndex(item);
    u16 item_;

    item_ = it->item;

    if (item_ != 0xFFFF) {
        while (item_ != iid) {
            item_ = (++it)->item;
            if (item_ == 0xFFFF)
                break;
        }
    }

    return it;
#endif
}

u8 GetSpellAssocCharCount(u16 item)
{
    return GetSpellAssocStructPtr(item)->count;
}

u16 GetSpellAssocEfxIndex(u16 item)
{
    return GetSpellAssocStructPtr(item)->efx;
}

struct ProcCmd *GetSpellAssocMapAnimProcScript(u16 item)
{
    return GetSpellAssocStructPtr(item)->pcmd_manim;
}

u8 GetSpellAssocReturnBool(int item)
{
    return GetSpellAssocStructPtr(item)->stat;
}

u8 GetSpellAssocFacing(u16 item)
{
    return GetSpellAssocStructPtr(item)->facing;
}

u8 GetSpellAssocFlashColor(u16 item)
{
    return GetSpellAssocStructPtr(item)->flash_color;
}

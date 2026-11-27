# -*- coding: utf-8 -*-
"""Crosshair quality-color mod builder (2026-11-27)

Adds a Tick to the master crosshair WBP (base.json):
- reads PlayerSettingsGame.colorBlindCustomColorPalette.groupMap
- picks Quality0..Quality5 by the held item's quality
- tints Dot/Left/Right/Top/Bottom

Colors come from the game's settings JSON; the mod never writes back,
so editing the file is enough to change them.
Output: build/SurvivorCrosshairs_WBP.uasset/.uexp and z_CrosshairQualityColors_P.pak

Paths can be overridden with environment variables:
  B4B_USMAP        usmap mappings for B4B 4.25
  B4B_BASE_JSON    base.json (SurvivorCrosshairs_WBP converted with kismet-analyzer)
  KISMET_ANALYZER  path to kismet-analyzer.exe
  REPAK            path to repak / repak_b4b.exe
"""
import copy
import io
import json
import os
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..'))
KA = os.environ.get('KISMET_ANALYZER')
REPAK = os.environ.get('REPAK')
M = os.environ.get('B4B_USMAP')
SRC = os.environ.get('B4B_BASE_JSON')
_missing = [n for n, v in (('KISMET_ANALYZER', KA), ('REPAK', REPAK),
                           ('B4B_USMAP', M), ('B4B_BASE_JSON', SRC)) if not v]
if _missing:
    raise SystemExit('Missing required environment variables: ' + ', '.join(_missing))
W = os.path.dirname(os.path.abspath(__file__))
OUTDIR = os.path.join(W, 'build')
OUT = os.path.join(OUTDIR, 'SurvivorCrosshairs_WBP.uasset')
PAK = os.path.join(W, 'z_CrosshairQualityColors_P.pak')

T = 'UAssetAPI.Kismet.Bytecode.Expressions.'


def E(t, **kw):
    d = {"$type": T + t + ', UAssetAPI'}
    d.update(kw)
    return d


def KPP(path, own):
    return {"$type": "UAssetAPI.Kismet.Bytecode.KismetPropertyPointer, UAssetAPI",
            "New": {"$type": "UAssetAPI.UnrealTypes.FFieldPath, UAssetAPI", "Path": path, "ResolvedOwner": own}}


def LV(p, o):
    return E('EX_LocalVariable', Variable=KPP(p, o))


def LOV(p, o):
    return E('EX_LocalOutVariable', Variable=KPP(p, o))


def IV(p, o):
    return E('EX_InstanceVariable', Variable=KPP(p, o))


def FF(n, p=()):
    return E('EX_FinalFunction', StackNode=n, Parameters=list(p))


def CM(n, p=()):
    return E('EX_CallMath', StackNode=n, Parameters=list(p))


def BC(v):
    return E('EX_ByteConst', Value=v)


def NC(v):
    return E('EX_NameConst', Value=v)


def size(e):
    tn = str(e.get('$type', '')).split('.')[-1].split(',')[0]
    if tn in ('EX_LocalVariable', 'EX_InstanceVariable', 'EX_LocalOutVariable'):
        return 9
    if tn == 'EX_NameConst':   # verified against a vanilla asset roundtrip: 13 bytes, not 9
        return 13
    if tn in ('EX_Nothing', 'EX_True', 'EX_False', 'EX_EndOfScript'):
        return 1
    if tn == 'EX_ByteConst':
        return 2
    if tn == 'EX_ObjectConst':
        return 9
    if tn in ('EX_FloatConst', 'EX_IntConst'):
        return 5
    if tn in ('EX_FinalFunction', 'EX_CallMath'):
        return 1 + 8 + sum(size(p) for p in (e.get('Parameters') or [])) + 1
    if tn == 'EX_Context':
        return 13 + size(e['ObjectExpression']) + size(e['ContextExpression'])
    if tn == 'EX_Let':
        return 1 + 8 + 9 + size(e['Expression'])
    if tn == 'EX_LetObj':
        return 1 + 9 + size(e['AssignmentExpression'])
    if tn == 'EX_LetBool':
        return 1 + 9 + size(e['AssignmentExpression'])
    if tn == 'EX_JumpIfNot':
        return 1 + 4 + size(e['BooleanExpression'])
    if tn == 'EX_Jump':
        return 5
    if tn == 'EX_Return':
        return 1 + size(e['ReturnExpression'])
    if tn == 'EX_StructMemberContext':
        return 1 + 8 + size(e['StructExpression'])
    if tn == 'EX_StructConst':
        return 16 + sum(size(v) for v in (e.get('Value') or []))
    raise Exception('size unknown ' + tn)


src = json.load(open(SRC, encoding='utf-8'))
Ex, Im = src['Exports'], src['Imports']
CLASS_IDX = 4
CLASS_PKG = CLASS_IDX + 1
TICK_IDX = [i for i, e in enumerate(Ex) if e.get('ObjectName') == 'Tick'][0]
TICK_PKG = TICK_IDX + 1
OWNER = TICK_PKG
print('tick export idx', TICK_IDX, '-> owner', OWNER)

new_names = []


def need(n):
    if n not in src['NameMap'] and n not in new_names:
        new_names.append(n)


pkg = {}
for i, im in enumerate(Im):
    if im.get('ClassName') == 'Package':
        pkg[im.get('ObjectName')] = -(i + 1)


def add_import(name, outer, cls, class_pkg='/Script/CoreUObject'):
    Im.append({"$type": "UAssetAPI.Import, UAssetAPI", "ObjectName": name, "OuterIndex": outer,
               "ClassPackage": class_pkg, "ClassName": cls, "PackageName": None, "bImportOptional": False})
    need(name)
    return -len(Im)


def find_import(name):
    for i, im in enumerate(Im):
        if im.get('ObjectName') == name:
            return -(i + 1)
    return None


def find_class_import(name):
    for i, im in enumerate(Im):
        if im.get('ObjectName') == name and im.get('ClassName') == 'Class':
            return -(i + 1)
    return None


i_item = find_import('Item')
i_itemrow = find_import('ItemRow') or add_import('ItemRow', pkg['/Script/Gobi'], 'ScriptStruct')
i_lincolor = find_import('LinearColor') or add_import('LinearColor', pkg['/Script/CoreUObject'], 'ScriptStruct')
i_getrow = find_import('GetItemRow') or add_import('GetItemRow', i_item, 'Function')
i_makecolor = find_import('MakeColor') or add_import('MakeColor', -5, 'Function')
i_setcolor = find_import('SetColorAndOpacity') or add_import('SetColorAndOpacity', -12, 'Function')
i_getsettings = find_import('GetOwningPlayerSettings')
if not i_getsettings:
    sys.exit('GetOwningPlayerSettings import missing')
i_psclass = find_class_import('PlayerSettingsGame')
if not i_psclass:
    sys.exit('PlayerSettingsGame class import missing')
i_getpalette = find_import('GetColorBlindGroupPalette') or add_import(
    'GetColorBlindGroupPalette', i_psclass, 'Function')
i_palette = find_import('ColorBlindGroupPalette') or add_import(
    'ColorBlindGroupPalette', pkg['/Script/Gobi'], 'ScriptStruct')
# BlueprintMapLibrary is a class inside the /Script/Engine package
# (matches the real import in New Blood's SG_ModSettingsV1)
bplib_class = find_class_import('BlueprintMapLibrary') or add_import(
    'BlueprintMapLibrary', pkg['/Script/Engine'], 'Class')
i_mapfind = find_import('Map_Find') or add_import('Map_Find', bplib_class, 'Function')
i_syslib = find_class_import('KismetSystemLibrary') or add_import('KismetSystemLibrary', pkg['/Script/Engine'], 'Class')
i_isvalid = find_import('IsValid') or add_import('IsValid', i_syslib, 'Function')
print('imports', dict(getsettings=i_getsettings, psclass=i_psclass, getpalette=i_getpalette,
                      palette=i_palette, mapfind=i_mapfind, bplib=bplib_class, isvalid=i_isvalid))

QUALITY_KEYS = ['Quality%d' % k for k in range(6)]
for k in QUALITY_KEYS:
    need(k)
need('GroupMap')
for w in ('Dot', 'Left', 'Right', 'Top', 'Bottom'):
    need(w)

VAR_ROW = 'CallFunc_GetItemRow_ReturnValue'
VAR_Q = 'CallFunc_GetItemRow_ReturnValue_1'
VAR_PS = 'CallFunc_GetOwningPlayerSettings_ReturnValue'
VAR_PAL = 'CallFunc_GetColorBlindGroupPalette_ReturnValue'
VAR_C = 'CallFunc_MakeColor_ReturnValue'

# ---- local variable declarations ----
lp_tmpl = copy.deepcopy(Ex[TICK_IDX]['LoadedProperties'][2])   # FObjectProperty
enum_tmpl = copy.deepcopy(Ex[TICK_IDX]['LoadedProperties'][3])  # FEnumProperty


def prop_object(name, cls_imp):
    p = copy.deepcopy(lp_tmpl)
    p['Name'] = name
    p['PropertyClass'] = cls_imp
    p['PropertyFlags'] = 'CPF_None'
    return p


def prop_struct(name, struct_imp, esize):
    p = copy.deepcopy(lp_tmpl)
    p['$type'] = 'UAssetAPI.FieldTypes.FStructProperty, UAssetAPI'
    p.pop('PropertyClass', None)
    p['Struct'] = struct_imp
    p['ElementSize'] = esize
    p['SerializedType'] = 'StructProperty'
    p['PropertyFlags'] = 'CPF_None'
    p['Name'] = name
    return p


Loaded = Ex[TICK_IDX]['LoadedProperties']
# skip variables that already exist
existing = {p.get('Name') for p in Loaded}
if VAR_ROW not in existing:
    Loaded.append(prop_struct(VAR_ROW, i_itemrow, 1016))
if VAR_Q not in existing:
    # quality enum variable (EItemQuality)
    p = copy.deepcopy(enum_tmpl)
    p['Name'] = VAR_Q
    p['Enum'] = find_import('EItemQuality') or add_import('EItemQuality', pkg['/Script/Gobi'], 'Enum')
    p['PropertyFlags'] = 'CPF_None'
    Loaded.append(p)
if VAR_PS not in existing:
    Loaded.append(prop_object(VAR_PS, i_psclass))
if VAR_PAL not in existing:
    Loaded.append(prop_struct(VAR_PAL, i_palette, 0x50))
if VAR_C not in existing:
    Loaded.append(prop_struct(VAR_C, i_lincolor, 16))

# ---- bytecode ----
old = Ex[TICK_IDX]['ScriptBytecode']
# master Tick: pawn / inventory / item (3 statements) + 11 tail statements
assert len(old) == 14, len(old)
head, tail = old[:3], old[3:]

stmts = list(head)

# Row = item.GetItemRow()
row_body = FF(i_getrow)
stmts.append(E('EX_Let', Value=KPP([VAR_ROW], OWNER), Variable=LV([VAR_ROW], OWNER),
               Expression=E('EX_Context', ObjectExpression=LV(['CallFunc_GetSelectedItem_ReturnValue'], OWNER),
                            Offset=size(row_body), PropertyType=0, RValuePointer=KPP([VAR_ROW], OWNER),
                            ContextExpression=row_body)))

# Q = Row.Quality
smc = E('EX_StructMemberContext', StructMemberExpression=KPP(['Quality'], i_itemrow),
        StructExpression=LV([VAR_ROW], OWNER))
stmts.append(E('EX_Let', Value=KPP([VAR_Q], OWNER), Variable=LV([VAR_Q], OWNER), Expression=smc))

VAR_PAWN = 'CallFunc_GetOwningPlayerPawn_ReturnValue'

# guard 1: skip everything when Pawn is not valid (main menu / loading) - avoids null deref
stmts.append(E('EX_JumpIfNot', CodeOffset=0,
               BooleanExpression=CM(i_isvalid, [LV([VAR_PAWN], OWNER)])))
gate_pawn = len(stmts) - 1

# PS = GetOwningPlayerSettings()
stmts.append(E('EX_LetObj', VariableExpression=LV([VAR_PS], OWNER),
               AssignmentExpression=FF(i_getsettings)))

# guard 2: skip when the player settings object is null
stmts.append(E('EX_JumpIfNot', CodeOffset=0,
               BooleanExpression=CM(i_isvalid, [LV([VAR_PS], OWNER)])))
gate_ps = len(stmts) - 1

# PAL = PS.GetColorBlindGroupPalette()
pal_body = FF(i_getpalette)
stmts.append(E('EX_Let', Value=KPP([VAR_PAL], OWNER), Variable=LV([VAR_PAL], OWNER),
               Expression=E('EX_Context', ObjectExpression=LV([VAR_PS], OWNER),
                            Offset=size(pal_body), PropertyType=0, RValuePointer=KPP([VAR_PAL], OWNER),
                            ContextExpression=pal_body)))


def gm_expr():
    return E('EX_StructMemberContext', StructMemberExpression=KPP(['GroupMap'], i_palette),
             StructExpression=LV([VAR_PAL], OWNER))


# C = white (fallback when a key is missing)
stmts.append(E('EX_Let', Value=KPP([VAR_C], OWNER), Variable=LV([VAR_C], OWNER),
               Expression=CM(i_makecolor, [E('EX_FloatConst', Value=1.0)] * 4)))

# six branches: Map_Find(GroupMap, "Quality<k>", C)
jump_idxs = []
for k in range(6):
    cond = CM(-62, [LV([VAR_Q], OWNER), BC(k)])   # EqualEqual_ByteByte
    stmts.append(E('EX_JumpIfNot', CodeOffset=0, BooleanExpression=cond))
    jump_idxs.append(len(stmts) - 1)
    # matches the real Map_Find call in New Blood's SG_ModSettingsV1:
# EX_FinalFunction with an EX_LocalVariable out parameter
    stmts.append(FF(i_mapfind, [gm_expr(), NC(QUALITY_KEYS[k]), LV([VAR_C], OWNER)]))


# tint the five images
def setcolor(widget):
    body = FF(i_setcolor, [LV([VAR_C], OWNER)])
    return E('EX_Context', ObjectExpression=IV([widget], CLASS_PKG), Offset=size(body),
             PropertyType=0, RValuePointer=KPP([], 0), ContextExpression=body)


for w in ('Dot', 'Left', 'Right', 'Top', 'Bottom'):
    stmts.append(setcolor(w))

TAIL_START = len(stmts)   # start of the tail block (guard jump target)
stmts += list(tail)

sizes = [size(s) for s in stmts]
starts = []
c = 0
for s in sizes:
    starts.append(c)
    c += s
END = c

TAIL = TAIL_START
tail_jumpifnot = TAIL + 3
tail_jump = TAIL + 6
assert stmts[tail_jumpifnot].get('$type', '').endswith('EX_JumpIfNot, UAssetAPI'), stmts[tail_jumpifnot]['$type']
assert stmts[tail_jump].get('$type', '').endswith('EX_Jump, UAssetAPI'), stmts[tail_jump]['$type']
else_start = starts[TAIL + 7]
ret_start = starts[TAIL + 9]
stmts[tail_jumpifnot]['CodeOffset'] = else_start
stmts[tail_jump]['CodeOffset'] = ret_start
stmts[gate_pawn]['CodeOffset'] = starts[TAIL_START]
stmts[gate_ps]['CodeOffset'] = starts[TAIL_START]

for idx in jump_idxs:
    stmts[idx]['CodeOffset'] = starts[idx + 2]

EXPECTED = c
print('expected tick size', EXPECTED, 'else', else_start, 'ret', ret_start)

tick = Ex[TICK_IDX]
tick['ScriptBytecode'] = stmts
tick['ScriptBytecodeSize'] = 0
tick['ScriptBytecodeRaw'] = None
for n in new_names:
    src['NameMap'].append(n)

os.makedirs(OUTDIR, exist_ok=True)
jp = os.path.join(OUTDIR, 'build.json')
io.open(jp, 'w', encoding='utf-8').write(json.dumps(src, ensure_ascii=False))


def ser():
    r = subprocess.run([KA, '--ue-version', 'VER_UE4_25', '-m', M, 'from-json', OUT],
                       input=open(jp, 'rb').read(), capture_output=True)
    return r.returncode, (r.stdout + r.stderr).decode('utf-8', 'replace')


ok = False
for attempt in range(40):
    rc, err = ser()
    if rc == 0 and 'Unhandled' not in err and 'Error' not in err:
        ok = True
        break
    m = None
    import re
    mm = re.search(r"dummy FName '([^']+)'", err)
    if mm:
        nm = mm.group(1)
        print('add name', nm)
        src['NameMap'].append(nm)
        io.open(jp, 'w', encoding='utf-8').write(json.dumps(src, ensure_ascii=False))
        continue
    print('SER FAIL\n', err[:4000])
    sys.exit(1)
if not ok:
    print('too many retries')
    sys.exit(1)
print('serialized', os.path.getsize(OUT), os.path.getsize(OUT.replace('.uasset', '.uexp')))

q = subprocess.run([KA, '--ue-version', 'VER_UE4_25', '-m', M, 'to-json', OUT], capture_output=True)
v = json.loads(q.stdout.decode('utf-8'))
vt = [e for e in v['Exports'] if e.get('ObjectName') == 'Tick'][0]
print('readback size', vt['ScriptBytecodeSize'], 'expected', EXPECTED)
bad = 0


def chk(x):
    global bad
    if isinstance(x, dict):
        if str(x.get('$type', '')).endswith('EX_Context, UAssetAPI') and x['Offset'] != size(x['ContextExpression']):
            bad += 1
        for y in x.values():
            chk(y)
    elif isinstance(x, list):
        for y in x:
            chk(y)


chk(vt['ScriptBytecode'])
print('bad offsets', bad)
assert vt['ScriptBytecodeSize'] == EXPECTED and bad == 0

# ---- packing ----
stage = os.path.join(W, 'stage')
reldir = os.path.join('Gobi', 'Content', 'UI', 'Widgets', 'Ingame', 'HUD', 'Crosshairs')
dst = os.path.join(stage, reldir)
if os.path.isdir(stage):
    import shutil
    shutil.rmtree(stage)
os.makedirs(dst, exist_ok=True)
for ext in ('.uasset', '.uexp'):
    shutil.copy2(os.path.join(OUTDIR, 'SurvivorCrosshairs_WBP' + ext), os.path.join(dst, 'SurvivorCrosshairs_WBP' + ext))
subprocess.run([REPAK, 'pack', stage, PAK, '--version', 'V9', '--mount-point', '../../../'], check=True)
print('pak ->', PAK, os.path.getsize(PAK), 'bytes')
r = subprocess.run([REPAK, 'list', PAK], capture_output=True, text=True)
print(r.stdout.strip() or r.stderr.strip())

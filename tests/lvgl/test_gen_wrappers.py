#!/usr/bin/env python3
"""tools/lvgl_gen/gen.py on a small synthetic LVGL API database (no LVGL or pycparser needed):

* every generated wrapper calls LVGL between MCS_LVGL_LOCK() and MCS_LVGL_UNLOCK(), and
  wraps results for C# only after the unlock (except strings, copied while locked);
* image sources LVGL keeps as bare pointers (style image sources, image-button parts)
  go through lvb_arg_src_kept, keyed by the selector / state.

    python3 tests/lvgl/test_gen_wrappers.py
"""
import os, re, sys, tempfile, json

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', '..', 'tools', 'lvgl_gen'))
import gen  # noqa: E402


def T(name):
    return {'k': 'name', 'name': name}


def P(name, quals=()):
    return {'k': 'ptr', 'to': dict(T(name), quals=list(quals))}


def fn(params, ret, ret_c):
    return {'type': {'k': 'func', 'params': [{'name': n, 'type': t} for n, t, _ in params], 'ret': ret, 'variadic': False},
            'params_c': [c for _, _, c in params] or ['void'], 'ret_c': ret_c, 'conds': [], 'file': 'lv_test.h', 'doc': {}}


OBJ = ('obj', P('lv_obj_t'), 'lv_obj_t *')
DB = {
    'tag': 'v9.2.2',
    'typedefs': {
        'lv_obj_t': {'type': {'k': 'struct', 'name': '_lv_obj_t'}},
        'lv_style_t': {'type': {'k': 'struct', 'name': '_lv_style_t'}},
        'lv_style_selector_t': {'type': T('uint32_t')},
        'lv_imagebutton_state_t': {'type': {'k': 'enum'}},
    },
    'structs': {},
    'macros': {'alias': {}, 'int': [], 'str': []},
    'enums': {}, 'externs': {},
    'functions': {
        'lv_obj_set_x': fn([OBJ, ('x', T('int32_t'), 'int32_t')], T('void'), 'void'),
        'lv_obj_get_width': fn([OBJ], T('int32_t'), 'int32_t'),
        'lv_obj_has_state': fn([OBJ, ('state', T('uint32_t'), 'uint32_t')], T('bool'), 'bool'),
        'lv_obj_get_style_bg_color': fn([OBJ, ('part', T('uint32_t'), 'uint32_t')], T('lv_color_t'), 'lv_color_t'),
        'lv_label_get_text': fn([OBJ], P('char'), 'char *'),
        'lv_label_set_text': fn([OBJ, ('text', P('char', ['const']), 'const char *')], T('void'), 'void'),
        'lv_obj_create': fn([('parent', P('lv_obj_t'), 'lv_obj_t *')], P('lv_obj_t'), 'lv_obj_t *'),
        'lv_obj_get_parent': fn([OBJ], P('lv_obj_t'), 'lv_obj_t *'),
        'lv_obj_set_style_bg_image_src': fn([OBJ, ('value', P('void', ['const']), 'const void *'),
                                             ('selector', T('lv_style_selector_t'), 'lv_style_selector_t')], T('void'), 'void'),
        'lv_style_set_bg_image_src': fn([('style', P('lv_style_t'), 'lv_style_t *'),
                                         ('value', P('void', ['const']), 'const void *')], T('void'), 'void'),
        'lv_imagebutton_set_src': fn([OBJ, ('state', T('lv_imagebutton_state_t'), 'lv_imagebutton_state_t'),
                                      ('src_left', P('void', ['const']), 'const void *'),
                                      ('src_mid', P('void', ['const']), 'const void *'),
                                      ('src_right', P('void', ['const']), 'const void *')], T('void'), 'void'),
    },
}

failures = []


def check(cond, what):
    if not cond:
        failures.append(what)


with tempfile.TemporaryDirectory() as d:
    path = os.path.join(d, 'v9.2.2.json')
    with open(path, 'w') as f:
        json.dump(DB, f)
    renames = os.path.join(gen.HERE, 'renames.json')
    saved = open(renames).read() if os.path.isfile(renames) else None
    try:
        out = os.path.join(d, 'api.inc')
        gen.Gen([gen.Tag(path)]).write(out)
    finally:   # a one-tag run reads renames.json; never let the test rewrite it
        if saved is not None and open(renames).read() != saved:
            open(renames, 'w').write(saved)
    text = open(out).read()

wrappers = dict(re.findall(r'static mcs_value_t (lvw_\w+)\(mcs_vm_t\* vm[^{]*\{\n(.*?)\n\}', text, re.S))
for name in DB['functions']:
    body = wrappers.get('lvw_' + name)
    check(body is not None, name + ': no wrapper generated')
    if body is None:
        continue
    lock, unlock = body.find('MCS_LVGL_LOCK();'), body.find('MCS_LVGL_UNLOCK();')
    call = body.find(name + '(')
    check(0 <= lock < call < unlock, name + ': the LVGL call is not inside MCS_LVGL_LOCK/UNLOCK')
    check(body.count('MCS_LVGL_LOCK();') == 1 and body.count('MCS_LVGL_UNLOCK();') == 1, name + ': unbalanced lock')
    tail = body[unlock:]
    if 'lvb_ret_ptr' in body or 'lvb_ret_created' in body:
        check('lvb_ret_ptr' in tail or 'lvb_ret_created' in tail, name + ': object wrapped while locked')
    if 'lvb_ret_str' in body:
        check('lvb_ret_str' not in tail, name + ': string copied after the unlock')

b = wrappers.get('lvw_lv_obj_set_style_bg_image_src', '')
check('lvb_arg_src_kept(vm, argv[1], (const void*)a0, SL_SRC_OBJ' in b and '(uintptr_t)a2)' in b,
      'style image source: not kept per object and selector')
check(b.find('a2 = ') < b.find('lvb_arg_src_kept'), 'style image source: converted before its selector')
b = wrappers.get('lvw_lv_style_set_bg_image_src', '')
check('SL_SRC_STYLE' in b and ', 0));' in b, 'style setter: not kept per style')
b = wrappers.get('lvw_lv_imagebutton_set_src', '')
check(b.count('lvb_arg_src_kept') == 3 and '(uintptr_t)a1)' in b, 'image button parts: not kept per state')
check('lvb_keep_for(vm, a0, "lv_imagebutton_set_src"' not in b, 'image button: still keeps the state argument')
b = wrappers.get('lvw_lv_label_set_text', '')
check('lvb_arg_src_kept' not in b, 'label text must stay a plain (copied) string')

if failures:
    print('FAIL test_gen_wrappers:\n  ' + '\n  '.join(failures))
    sys.exit(1)
print('PASS test_gen_wrappers (%d wrappers locked, kept image sources)' % len(DB['functions']))

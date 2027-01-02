# SPDX-License-Identifier: GPL-3.0-only
"""Transpilador Python -> C bare-metal (pi32v2) para slots de efeito em slots_py/*.py.

Permite escrever um efeito em um subconjunto limpo e tipado de Python que:
  1. Roda diretamente no simulador WAV (`python tgfx.py proto slots_py/<nome>.py ...`)
  2. É convertido automaticamente em `firmware/slots/<nome>.h` + `<nome>.c` sem float,
     sem libc, sem .data e sem avisos do clang (`-Wall -Wextra`).

Regras suportadas:
  * Metadados globais:
      USE_MASTER = True / False
      KNOBS = ["VOLUME", "GAIN", ...]
      CONSTANTE = 1234                 (ou expressões inteiras)
      TABELA = [1, 2, 3, ...]          (vira static const s32 em .rodata)
      STATE = {"campo": 0, "fase": ("u32", 0)}        (opcional; também inferido!)
      RAM_A = {"buf": ("s16", 32768)}                 (opcional; também inferido por zeros(N)!)
      RAM_B = {"buf2": ("s16", 65536)}                (opcional)
  * Funções de callback (mesmas da fx_api.h):
      init(ctx), control(ctx), process(ctx, L, R, n), on_tap(ctx, button), on_hold(ctx, button)
  * Funções auxiliares:
      def minha_funcao(x, y): ...      (vira static inline s32)
"""
import ast
import re
from pathlib import Path

from . import fixed, project

GENERATED_TAG = "AUTO-GENERATED from slots_py/"
FX_STATE_SIZE = 2048
FX_RAM_A_SIZE = 0x28000
FX_RAM_B_SIZE = 0x30000

VALID_TYPES = {"s32", "u32", "s16", "u16", "s8", "u8", "int"}
TYPE_SIZES = {"s32": 4, "u32": 4, "int": 4, "s16": 2, "u16": 2, "s8": 1, "u8": 1}
CALLBACKS = {"init", "control", "process"}
RESERVED_ACTION_IDS = {"none", "bypass", "focus"}
FX_MAX_ACTIONS = 8

Q_SCALE_FUNCS = {"q12": 12, "q15": 15, "q8": 8, "q4": 4}
CONST_UNIT_FUNCS = {
    "db_to_q12": (fixed.db_to_q12, 1, 1),
    "lowpass_coeff_q15": (fixed.lowpass_coeff_q15, 1, 2),
    "ms_to_samples": (fixed.ms_to_samples, 1, 2),
    "hz_to_lfo_step": (fixed.hz_to_lfo_step, 1, 2),
}

TYPE_MAP = {
    "s32": "s32",
    "u32": "u32",
    "s16": "s16",
    "u16": "u16",
    "s8": "signed char",
    "u8": "u8",
    "int": "s32",
}

META_GLOBALS = {"USE_MASTER", "PEDAL_COLOR", "PEDAL_TAG", "KNOBS", "KNOB_LABELS", "KNOB_RANGES", "KNOB_UNITS", "DEFAULT_KNOBS", "BUTTON_LABELS", "STATE", "STATE_TYPES", "RAM_A", "RAM_B"}


class TranspileError(project.TgfxError):
    """Erro de tradução Python -> C com arquivo e linha."""


def _c_type(t):
    if t not in TYPE_MAP:
        raise TranspileError("tipo não suportado: %r (use s32, u32, s16, u16, s8, u8)" % (t,))
    return TYPE_MAP[t]


class _NotConst(Exception):
    """Expressão depende de variável em tempo de execução (não é constante)."""


def _const_eval_num(node, env, path):
    """Avalia expressão numérica constante (int ou float) para dobramento em tempo de transpilação."""
    if isinstance(node, ast.Constant):
        if isinstance(node.value, bool):
            return int(node.value)
        if isinstance(node.value, (int, float)):
            return node.value
        raise _NotConst()
    if isinstance(node, ast.Name):
        if node.id in env:
            return env[node.id]
        if node.id == "FS":
            return fixed.FS
        if node.id == "BLOCK":
            return fixed.BLOCK
        raise _NotConst()
    if isinstance(node, ast.UnaryOp):
        v = _const_eval_num(node.operand, env, path)
        if isinstance(node.op, ast.USub):
            return -v
        if isinstance(node.op, ast.UAdd):
            return v
        raise _NotConst()
    if isinstance(node, ast.BinOp):
        a = _const_eval_num(node.left, env, path)
        b = _const_eval_num(node.right, env, path)
        if isinstance(node.op, ast.Add):
            return a + b
        if isinstance(node.op, ast.Sub):
            return a - b
        if isinstance(node.op, ast.Mult):
            return a * b
        if isinstance(node.op, ast.Div):
            return a / b
        if isinstance(node.op, ast.FloorDiv):
            return a // b
        if isinstance(node.op, ast.Pow):
            return a ** b
        raise _NotConst()
    if isinstance(node, ast.Call):
        return _eval_const_call(node, env, path)
    raise _NotConst()


def _eval_const_call(node, env, path):
    """Dobra chamadas constantes a q12/q15/q8/q4/q e conversores musicais em inteiros."""
    if not isinstance(node.func, ast.Name):
        raise _NotConst()
    fn = node.func.id
    if fn in Q_SCALE_FUNCS:
        if node.keywords or len(node.args) != 1:
            raise TranspileError("%s:%d: %s() espera exatamente 1 argumento" % (path, node.lineno, fn))
        val = _const_eval_num(node.args[0], env, path)
        return fixed.q(val, Q_SCALE_FUNCS[fn])
    if fn == "q":
        if len(node.args) not in (1, 2):
            raise TranspileError("%s:%d: q() espera 1 ou 2 argumentos: q(x, bits=12)" % (path, node.lineno))
        bits_node = node.args[1] if len(node.args) == 2 else None
        for kw in node.keywords:
            if kw.arg == "bits":
                if bits_node is not None:
                    raise TranspileError("%s:%d: argumento 'bits' duplicado em q()" % (path, node.lineno))
                bits_node = kw.value
            else:
                raise TranspileError("%s:%d: argumento nomeado não suportado em q(): %s" % (path, node.lineno, kw.arg))
        val = _const_eval_num(node.args[0], env, path)
        bits = 12 if bits_node is None else _const_eval_int(bits_node, env, path)
        try:
            return fixed.q(val, bits)
        except ValueError as exc:
            raise TranspileError("%s:%d: %s" % (path, node.lineno, exc))
    if fn in CONST_UNIT_FUNCS:
        helper, min_args, max_args = CONST_UNIT_FUNCS[fn]
        if not (min_args <= len(node.args) <= max_args):
            raise TranspileError("%s:%d: %s() espera entre %d e %d argumento(s)" % (path, node.lineno, fn, min_args, max_args))
        vals = [_const_eval_num(a, env, path) for a in node.args]
        kwargs = {}
        for kw in node.keywords:
            if kw.arg == "fs" and max_args == 2:
                if len(node.args) >= 2:
                    raise TranspileError("%s:%d: argumento 'fs' duplicado em %s()" % (path, node.lineno, fn))
                kwargs["fs"] = _const_eval_num(kw.value, env, path)
            else:
                raise TranspileError("%s:%d: argumento nomeado não suportado em %s(): %s" % (path, node.lineno, fn, kw.arg))
        try:
            return int(helper(*vals, **kwargs))
        except (ValueError, ZeroDivisionError, OverflowError) as exc:
            raise TranspileError("%s:%d: erro em %s(): %s" % (path, node.lineno, fn, exc))
    raise _NotConst()


def _const_eval_int(node, env, path):
    """Avalia expressão inteira em tempo de transpilação (para tamanhos de buffer/constantes)."""
    if isinstance(node, ast.Constant):
        if isinstance(node.value, bool):
            return int(node.value)
        if isinstance(node.value, int):
            return node.value
        raise TranspileError("%s:%d: constante deve ser inteira, recebi %r" % (path, node.lineno, node.value))
    if isinstance(node, ast.Name):
        if node.id in env:
            return env[node.id]
        if node.id == "FS":
            return fixed.FS
        if node.id == "BLOCK":
            return fixed.BLOCK
        raise TranspileError("%s:%d: constante desconhecida '%s'" % (path, node.lineno, node.id))
    if isinstance(node, ast.Call):
        try:
            return _eval_const_call(node, env, path)
        except _NotConst:
            raise TranspileError("%s:%d: chamada constante não suportada" % (path, node.lineno))
    if isinstance(node, ast.UnaryOp):
        v = _const_eval_int(node.operand, env, path)
        if isinstance(node.op, ast.USub):
            return -v
        if isinstance(node.op, ast.UAdd):
            return v
        if isinstance(node.op, ast.Invert):
            return ~v
    if isinstance(node, ast.BinOp):
        a = _const_eval_int(node.left, env, path)
        b = _const_eval_int(node.right, env, path)
        if isinstance(node.op, ast.Add):
            return a + b
        if isinstance(node.op, ast.Sub):
            return a - b
        if isinstance(node.op, ast.Mult):
            return a * b
        if isinstance(node.op, ast.FloorDiv):
            return a // b
        if isinstance(node.op, ast.Mod):
            return a % b
        if isinstance(node.op, ast.LShift):
            return a << b
        if isinstance(node.op, ast.RShift):
            return a >> b
        if isinstance(node.op, ast.BitAnd):
            return a & b
        if isinstance(node.op, ast.BitOr):
            return a | b
        if isinstance(node.op, ast.BitXor):
            return a ^ b
        if isinstance(node.op, ast.Div):
            raise TranspileError("%s:%d: divisão '/' gera float; use '//' para divisão inteira" % (path, node.lineno))
    raise TranspileError("%s:%d: expressão constante não suportada" % (path, node.lineno))


def _is_zeros_call(node):
    return isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id == "zeros" and len(node.args) == 1


def _parse_schema_dict(dict_node, env, path, is_ram=False):
    out = {}
    if not isinstance(dict_node, ast.Dict):
        raise TranspileError("%s:%d: schema deve ser um dicionário Python" % (path, dict_node.lineno))
    for k_node, v_node in zip(dict_node.keys, dict_node.values):
        if not (isinstance(k_node, ast.Constant) and isinstance(k_node.value, str)):
            raise TranspileError("%s:%d: chave do schema deve ser string" % (path, dict_node.lineno))
        key = k_node.value
        if is_ram:
            if isinstance(v_node, ast.Tuple) and len(v_node.elts) == 2:
                if not (isinstance(v_node.elts[0], ast.Constant) and isinstance(v_node.elts[0].value, str)):
                    raise TranspileError("%s:%d: tipo do buffer '%s' deve ser string" % (path, v_node.lineno, key))
                tp = v_node.elts[0].value
                sz = _const_eval_int(v_node.elts[1], env, path)
            else:
                tp = "s16"
                sz = _const_eval_int(v_node, env, path)
            if tp not in VALID_TYPES or sz <= 0:
                raise TranspileError("%s:%d: buffer '%s' inválido (%s, %d)" % (path, v_node.lineno, key, tp, sz))
            out[key] = (tp, sz)
        else:
            if isinstance(v_node, ast.Tuple) and len(v_node.elts) >= 1:
                if not (isinstance(v_node.elts[0], ast.Constant) and isinstance(v_node.elts[0].value, str)):
                    raise TranspileError("%s:%d: tipo do campo '%s' deve ser string" % (path, v_node.lineno, key))
                tp = v_node.elts[0].value
            elif isinstance(v_node, ast.Constant) and isinstance(v_node.value, str):
                tp = v_node.value
            else:
                tp = "s32"
            if tp not in VALID_TYPES:
                raise TranspileError("%s:%d: tipo inválido '%s' no campo '%s'" % (path, v_node.lineno, tp, key))
            out[key] = tp
    return out


def _strip_outer_parens(expr_str):
    if len(expr_str) >= 2 and expr_str[0] == "(" and expr_str[-1] == ")":
        depth = 0
        for idx, ch in enumerate(expr_str):
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0 and idx < len(expr_str) - 1:
                    return expr_str
        return expr_str[1:-1]
    return expr_str


class _SlotTranspiler(object):
    def __init__(self, path, src):
        self.path = Path(path)
        self.name = self.path.stem
        self.NAME = self.name.upper()
        if not re.fullmatch(r"[a-z][a-z0-9_]*", self.name):
            raise TranspileError("%s: nome do efeito deve usar apenas letras minúsculas, números e _ (começando com letra)" % self.path)
        try:
            self.tree = ast.parse(src, filename=str(self.path))
        except SyntaxError as exc:
            raise TranspileError("%s:%d: erro de sintaxe Python: %s" % (self.path, exc.lineno or 0, exc.msg))

        self.knobs = []
        self.knob_labels = {}     # "KNOB_GAIN" -> "Drive"
        self.knob_ranges = {}     # índice 0..15 -> dict de parse_knob_range_spec
        self.consts = {}          # name -> int value
        self.const_exprs = []     # (name, c_expr)
        self.tables = []          # (name, c_type, [ints])
        self.state_fields = {}    # field -> type ("s32"|"u32"|...)
        self.biquad_fields = []   # lista de nomes para struct fx_biquad em state
        self._eq_stmt_map = {}    # id(ast.Assign) -> "_eq0", "_eq1", ...
        self.ram_a_fields = {}    # field -> (type, count)
        self.ram_b_fields = {}    # field -> (type, count)
        self.helpers = []         # ast.FunctionDef
        self.callbacks = {}       # name -> ast.FunctionDef
        self.actions = []         # lista de (act_id, label, ast.FunctionDef)
        self.ram_a_bytes = 0
        self.ram_b_bytes = 0
        self._cur_action_idx = -1

        # Contexto da função atual durante emissão
        self._fn_st_alias = set()
        self._fn_buf_alias = {}   # local_var -> (arena, field)
        self._fn_locals = {}      # local_var -> type
        self._fn_params = {}      # param -> type
        self._fn_used = set()     # params realmente usados
        self._fn_need_st = False
        self._fn_need_ra = False
        self._fn_need_rb = False
        self._fn_ctx_name = "ctx"
        self._fn_l_name = "L"
        self._fn_r_name = "R"
        self._fn_n_name = "n"
        self._in_init = False

    def err(self, node, msg):
        line = getattr(node, "lineno", 0)
        raise TranspileError("%s:%d: %s" % (self.path, line, msg))

    def _parse_knob_range_node(self, knob_enum, v_node):
        if not isinstance(v_node, (ast.Tuple, ast.List)) or len(v_node.elts) not in (2, 3, 4):
            self.err(v_node, "range do knob '%s' inválido: use (min, max) ou (min, max, 'q12'|'q15'|'q8'|'q4'|'int'|'snap'[, unit])" % knob_enum[5:])
        elts = v_node.elts
        # Caso especial: (q12(min), q12(max)[, unit]) com mesma escala
        if (len(elts) in (2, 3) and all(isinstance(e, ast.Call) and isinstance(e.func, ast.Name)
                                        and e.func.id in Q_SCALE_FUNCS and not e.keywords and len(e.args) == 1
                                        for e in elts[:2])
                and elts[0].func.id == elts[1].func.id):
            scale_name = elts[0].func.id
            try:
                u0 = _const_eval_num(elts[0].args[0], self.consts, self.path)
                u1 = _const_eval_num(elts[1].args[0], self.consts, self.path)
            except _NotConst:
                self.err(v_node, "limites de KNOB_RANGES['%s'] devem ser constantes" % knob_enum[5:])
            if len(elts) == 3:
                if not (isinstance(elts[2], ast.Constant) and isinstance(elts[2].value, str)):
                    self.err(elts[2], "unidade do knob '%s' deve ser string" % knob_enum[5:])
                spec = (u0, u1, scale_name, elts[2].value)
            else:
                spec = (u0, u1, scale_name)
        else:
            try:
                u0 = _const_eval_num(elts[0], self.consts, self.path)
                u1 = _const_eval_num(elts[1], self.consts, self.path)
            except _NotConst:
                self.err(v_node, "limites de KNOB_RANGES['%s'] devem ser constantes" % knob_enum[5:])
            if len(elts) == 4:
                if not (isinstance(elts[2], ast.Constant) and isinstance(elts[2].value, str)):
                    self.err(elts[2], "escala do knob '%s' deve ser string ('int', 'snap', 'q12', 'q15', 'q8' ou 'q4')" % knob_enum[5:])
                if not (isinstance(elts[3], ast.Constant) and isinstance(elts[3].value, str)):
                    self.err(elts[3], "unidade do knob '%s' deve ser string" % knob_enum[5:])
                spec = (u0, u1, elts[2].value, elts[3].value)
            elif len(elts) == 3:
                if not (isinstance(elts[2], ast.Constant) and isinstance(elts[2].value, str)):
                    self.err(elts[2], "escala do knob '%s' deve ser string ('int', 'snap', 'q12', 'q15', 'q8' ou 'q4')" % knob_enum[5:])
                spec = (u0, u1, elts[2].value)
            else:
                spec = (u0, u1)
        try:
            entry = fixed.parse_knob_range_spec(knob_enum[5:], spec)
        except ValueError as exc:
            self.err(v_node, str(exc))
        if entry["fw_lo"] is not None and not (-0x80000000 <= entry["fw_lo"] <= 0x7FFFFFFF):
            self.err(v_node, "limite mínimo de KNOB_RANGES['%s'] fora de s32: %s" % (knob_enum[5:], entry["fw_lo"]))
        if entry["fw_hi"] is not None and not (-0x80000000 <= entry["fw_hi"] <= 0x7FFFFFFF):
            self.err(v_node, "limite máximo de KNOB_RANGES['%s'] fora de s32: %s" % (knob_enum[5:], entry["fw_hi"]))
        return entry

    def _resolve_const_knob(self, node):
        if isinstance(node, ast.Name):
            if node.id.startswith("KNOB_") and node.id != "KNOB_NC":
                try:
                    enum_name = project.knob_enum_name(node.id)
                    return fixed.knob_index(enum_name), enum_name
                except (project.TgfxError, ValueError):
                    pass
            if node.id in self.consts and 0 <= self.consts[node.id] <= 14:
                idx = int(self.consts[node.id])
                return idx, "KNOB_" + fixed.KNOB_NAMES[idx]
        elif isinstance(node, ast.Constant):
            if isinstance(node.value, int) and not isinstance(node.value, bool) and 0 <= node.value <= 14:
                idx = int(node.value)
                return idx, "KNOB_" + fixed.KNOB_NAMES[idx]
            if isinstance(node.value, str):
                try:
                    enum_name = project.knob_enum_name(node.value)
                    return fixed.knob_index(enum_name), enum_name
                except (project.TgfxError, ValueError):
                    pass
        self.err(node, "knob_val() exige um knob constante (ex.: KNOB_GAIN)")

    def _parse_action_decorator(self, fn_node):
        for dec in fn_node.decorator_list:
            if isinstance(dec, ast.Call) and isinstance(dec.func, ast.Name) and dec.func.id == "action":
                if not dec.args or not (isinstance(dec.args[0], ast.Constant) and isinstance(dec.args[0].value, str)):
                    self.err(dec, '@action espera o ID como string (ex.: @action("echo", "Eco"))')
                act_id = dec.args[0].value.strip().lower()
                if not re.fullmatch(r"[a-z][a-z0-9_]*", act_id):
                    self.err(dec, "ID de ação inválido %r: use letras minúsculas, números e _" % act_id)
                if act_id in RESERVED_ACTION_IDS:
                    self.err(dec, "ID de ação %r é reservado (use outro nome)" % act_id)
                label = act_id
                if len(dec.args) >= 2:
                    if not (isinstance(dec.args[1], ast.Constant) and isinstance(dec.args[1].value, str)):
                        self.err(dec, "label de @action deve ser string")
                    label = dec.args[1].value.strip() or act_id
                return act_id, label
        return None

    def collect_module(self):
        state_types_hint = {}
        for stmt in self.tree.body:
            if isinstance(stmt, (ast.Import, ast.ImportFrom)):
                continue
            if isinstance(stmt, ast.Expr) and isinstance(stmt.value, ast.Constant) and isinstance(stmt.value.value, str):
                continue
            if isinstance(stmt, ast.FunctionDef):
                act_meta = self._parse_action_decorator(stmt)
                if act_meta is not None:
                    act_id, act_label = act_meta
                    if len(self.actions) >= FX_MAX_ACTIONS:
                        self.err(stmt, "máximo de %d ações registradas por efeito excedido" % FX_MAX_ACTIONS)
                    if any(a[0] == act_id for a in self.actions):
                        self.err(stmt, "ação @action(%r) duplicada" % act_id)
                    self.actions.append((act_id, act_label, stmt))
                elif stmt.name in CALLBACKS:
                    self.callbacks[stmt.name] = stmt
                elif stmt.name in ("on_tap", "on_hold"):
                    self.err(stmt, "%s() foi substituído pelo decorador @action(\"id\", \"Label\")" % stmt.name)
                else:
                    self.helpers.append(stmt)
                continue
            if isinstance(stmt, ast.Assign) and len(stmt.targets) == 1 and isinstance(stmt.targets[0], ast.Name):
                key = stmt.targets[0].id
                val = stmt.value
                if key == "KNOBS":
                    if isinstance(val, (ast.List, ast.Tuple)):
                        for elt in val.elts:
                            if not (isinstance(elt, ast.Constant) and isinstance(elt.value, str)):
                                self.err(elt, "cada item de KNOBS deve ser string")
                            self.knobs.append(project.knob_enum_name(elt.value))
                    elif isinstance(val, ast.Dict):
                        for k_node, v_node in zip(val.keys, val.values):
                            if not (isinstance(k_node, ast.Constant) and isinstance(k_node.value, str)):
                                self.err(k_node, "chave de KNOBS deve ser string")
                            if not (isinstance(v_node, ast.Constant) and isinstance(v_node.value, str)):
                                self.err(v_node, "label em KNOBS deve ser string")
                            enum_name = project.knob_enum_name(k_node.value)
                            self.knobs.append(enum_name)
                            self.knob_labels[enum_name] = v_node.value.strip()
                    else:
                        self.err(stmt, "KNOBS deve ser uma lista de strings ou dict {knob: label}")
                elif key == "KNOB_LABELS":
                    if not isinstance(val, ast.Dict):
                        self.err(stmt, "KNOB_LABELS deve ser um dicionário {knob: label}")
                    for k_node, v_node in zip(val.keys, val.values):
                        if not (isinstance(k_node, ast.Constant) and isinstance(k_node.value, str)):
                            self.err(k_node, "chave de KNOB_LABELS deve ser string")
                        if not (isinstance(v_node, ast.Constant) and isinstance(v_node.value, str)):
                            self.err(v_node, "label em KNOB_LABELS deve ser string")
                        enum_name = project.knob_enum_name(k_node.value)
                        self.knob_labels[enum_name] = v_node.value.strip()
                elif key == "KNOB_RANGES":
                    if not isinstance(val, ast.Dict):
                        self.err(stmt, "KNOB_RANGES deve ser um dicionário {knob: (min, max[, scale])}")
                    for k_node, v_node in zip(val.keys, val.values):
                        if not (isinstance(k_node, ast.Constant) and isinstance(k_node.value, str)):
                            self.err(k_node, "chave de KNOB_RANGES deve ser string")
                        enum_name = project.knob_enum_name(k_node.value)
                        self.knob_ranges[fixed.knob_index(enum_name)] = self._parse_knob_range_node(enum_name, v_node)
                elif key in ("USE_MASTER", "PEDAL_COLOR", "PEDAL_TAG", "DEFAULT_KNOBS", "KNOB_CHOICES", "KNOB_UNITS", "BUTTON_LABELS"):
                    continue
                elif key == "STATE":
                    self.state_fields.update(_parse_schema_dict(val, self.consts, self.path, is_ram=False))
                elif key == "STATE_TYPES":
                    state_types_hint.update(_parse_schema_dict(val, self.consts, self.path, is_ram=False))
                elif key == "RAM_A":
                    self.ram_a_fields.update(_parse_schema_dict(val, self.consts, self.path, is_ram=True))
                elif key == "RAM_B":
                    self.ram_b_fields.update(_parse_schema_dict(val, self.consts, self.path, is_ram=True))
                elif isinstance(val, (ast.List, ast.Tuple)):
                    items = [_const_eval_int(e, self.consts, self.path) for e in val.elts]
                    if not items:
                        self.err(stmt, "tabela '%s' não pode ser vazia" % key)
                    self.tables.append((key, "s32", items))
                else:
                    iv = _const_eval_int(val, self.consts, self.path)
                    self.consts[key] = iv
                    c_val = ("%du" % iv) if iv > 0x7FFFFFFF else str(iv)
                    self.const_exprs.append((key, c_val))
                continue
            self.err(stmt, "comando de topo não suportado no transpilador: %s" % type(stmt).__name__)

        if "process" not in self.callbacks:
            raise TranspileError("%s: o efeito precisa definir `def process(ctx, L, R, n):`" % self.path)

        # Aplica dicas de STATE_TYPES
        for k, v in state_types_hint.items():
            self.state_fields[k] = v

        # Descobre automaticamente campos de state e buffers zeros(N) em todas as funções
        self.ram_a_bytes = sum(TYPE_SIZES[tp] * cnt for tp, cnt in self.ram_a_fields.values())
        self.ram_b_bytes = sum(TYPE_SIZES[tp] * cnt for tp, cnt in self.ram_b_fields.values())
        for fn in list(self.callbacks.values()) + self.helpers:
            self._infer_fields(fn, state_types_hint)

        if self.ram_a_bytes > FX_RAM_A_SIZE:
            raise TranspileError("%s: RAM_A excede %d bytes (usando %d bytes)" % (self.path, FX_RAM_A_SIZE, self.ram_a_bytes))
        if self.ram_b_bytes > FX_RAM_B_SIZE:
            raise TranspileError("%s: RAM_B excede %d bytes (usando %d bytes)" % (self.path, FX_RAM_B_SIZE, self.ram_b_bytes))

    def _infer_fields(self, fn, hints):
        st_aliases = set()
        ctx_name = fn.args.args[0].arg if fn.args.args else "ctx"
        for node in ast.walk(fn):
            if isinstance(node, ast.Assign) and len(node.targets) == 1:
                tgt, val = node.targets[0], node.value
                if isinstance(tgt, ast.Name) and isinstance(val, ast.Attribute):
                    if isinstance(val.value, ast.Name) and val.value.id == ctx_name and val.attr == "state":
                        st_aliases.add(tgt.id)
        for node in ast.walk(fn):
            # Atribuição a st.campo = ...
            if isinstance(node, ast.Assign):
                for tgt in node.targets:
                    if self._is_st_attr(tgt, ctx_name, st_aliases):
                        field = tgt.attr
                        if _is_zeros_call(node.value):
                            sz = _const_eval_int(node.value.args[0], self.consts, self.path)
                            if sz <= 0:
                                self.err(node, "zeros(%d) inválido" % sz)
                            if field not in self.ram_a_fields and field not in self.ram_b_fields:
                                need = sz * 2
                                if self.ram_a_bytes + need <= FX_RAM_A_SIZE:
                                    self.ram_a_fields[field] = ("s16", sz)
                                    self.ram_a_bytes += need
                                else:
                                    self.ram_b_fields[field] = ("s16", sz)
                                    self.ram_b_bytes += need
                        elif field not in self.ram_a_fields and field not in self.ram_b_fields:
                            if field not in self.state_fields:
                                tp = hints.get(field, "s32")
                                if self._looks_unsigned(node.value):
                                    tp = "u32"
                                self.state_fields[field] = tp
            elif isinstance(node, ast.AugAssign):
                if self._is_st_attr(node.target, ctx_name, st_aliases):
                    field = node.target.attr
                    if field not in self.ram_a_fields and field not in self.ram_b_fields and field not in self.state_fields:
                        self.state_fields[field] = hints.get(field, "s32")
            # Chamada L[i], R[i] = eq_dip_lr(st, xL, xR, freq_hz, gain_db, q=2.0)
            if isinstance(node, ast.Assign) and len(node.targets) == 1 \
                    and isinstance(node.targets[0], ast.Tuple) \
                    and isinstance(node.value, ast.Call) \
                    and isinstance(node.value.func, ast.Name) \
                    and node.value.func.id == "eq_dip_lr":
                bq_name = "_eq%d" % len(self.biquad_fields)
                self.biquad_fields.append(bq_name)
                self.state_fields[bq_name + "_key"] = "u32"
                self._eq_stmt_map[id(node)] = bq_name
            # Se st.fase for passada para sin_q12 / hann_q12, garanta u32
            elif isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id in ("sin_q12", "hann_q12"):
                if node.args and self._is_st_attr(node.args[0], ctx_name, st_aliases):
                    f = node.args[0].attr
                    if f not in self.ram_a_fields and f not in self.ram_b_fields:
                        self.state_fields[f] = "u32"
            # Se usar knob_snap ou knob_val de um knob 'snap', reserva u8 _snap_<knob> em state
            elif isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id in ("knob_snap", "knob_val"):
                if len(node.args) >= 2:
                    idx, c_k = self._resolve_const_knob(node.args[1])
                    if node.func.id == "knob_snap" or (idx in self.knob_ranges and self.knob_ranges[idx]["scale"] == "snap"):
                        self.state_fields["_snap_" + c_k[5:].lower()] = "u8"

    def _is_st_attr(self, node, ctx_name, st_aliases):
        if not isinstance(node, ast.Attribute):
            return False
        if isinstance(node.value, ast.Name) and node.value.id in st_aliases:
            return True
        if isinstance(node.value, ast.Attribute) and isinstance(node.value.value, ast.Name) \
                and node.value.value.id == ctx_name and node.value.attr == "state":
            return True
        return False

    def _looks_unsigned(self, expr):
        if isinstance(expr, ast.Call) and isinstance(expr.func, ast.Name) and expr.func.id == "u32":
            return True
        if isinstance(expr, ast.BinOp) and isinstance(expr.op, ast.BitAnd) and isinstance(expr.right, ast.Constant):
            if expr.right.value == 0xFFFFFFFF:
                return True
        return False

    def _buf_arena(self, field):
        if field in self.ram_a_fields:
            self._fn_need_ra = True
            return "ram_a"
        if field in self.ram_b_fields:
            self._fn_need_rb = True
            return "ram_b"
        return None

    # ------------------------------------------------------------------ emissão de expressões

    def _emit_expr(self, node):
        if isinstance(node, ast.Constant):
            if isinstance(node.value, bool):
                return "1" if node.value else "0"
            if isinstance(node.value, int):
                v = node.value
                if v > 0x7FFFFFFF:
                    return "%du" % v
                if v < -0x80000000:
                    self.err(node, "inteiro fora de 32 bits: %d" % v)
                if v == -0x80000000:
                    return "(-2147483647 - 1)"
                return str(v)
            if isinstance(node.value, float):
                self.err(node, "float (%r) não é permitido no firmware; use ponto fixo (Q12/Q15)" % (node.value,))
            self.err(node, "literal não suportado: %r" % (node.value,))

        if isinstance(node, ast.Name):
            if node.id == self._fn_l_name and self._fn_l_name:
                self._fn_used.add("left_buf")
                return "left_buf"
            if node.id == self._fn_r_name and self._fn_r_name:
                self._fn_used.add("right_buf")
                return "right_buf"
            if node.id == self._fn_n_name and self._fn_n_name:
                self._fn_used.add("num_frames")
                return "num_frames"
            if node.id in self._fn_params:
                self._fn_used.add(node.id)
            if node.id in self._fn_buf_alias:
                arena, field = self._fn_buf_alias[node.id]
                return "%s->%s" % (arena, field)
            return node.id

        if isinstance(node, ast.Attribute):
            # st.campo ou ctx.state.campo
            if self._is_st_attr(node, self._fn_ctx_name, self._fn_st_alias):
                arena = self._buf_arena(node.attr)
                if arena is not None:
                    return "%s->%s" % (arena, node.attr)
                self._fn_need_st = True
                return "st->%s" % node.attr
            if isinstance(node.value, ast.Name) and node.value.id == self._fn_ctx_name:
                self._fn_used.add(self._fn_ctx_name)
                if node.attr in ("knob", "knob_changed", "bank", "bypassed", "rgb", "popup_t", "popup_seg", "dbg"):
                    return "%s->%s" % (self._fn_ctx_name, node.attr)
                self.err(node, "campo desconhecido em ctx: ctx.%s" % node.attr)
            self.err(node, "acesso a atributo não suportado: .%s" % node.attr)

        if isinstance(node, ast.Subscript):
            # Tratamento especial para ctx.knob[k]
            if isinstance(node.value, ast.Attribute) and isinstance(node.value.value, ast.Name) \
                    and node.value.value.id == self._fn_ctx_name and node.value.attr == "knob":
                self._fn_used.add(self._fn_ctx_name)
                return "(s32)%s->knob[%s]" % (self._fn_ctx_name, self._emit_expr(node.slice))
            base = self._emit_expr(node.value)
            idx = self._emit_expr(node.slice)
            return "%s[%s]" % (base, idx)

        if isinstance(node, ast.UnaryOp):
            op = self._emit_expr(node.operand)
            if isinstance(node.op, ast.USub):
                return "(-(%s))" % op
            if isinstance(node.op, ast.UAdd):
                return "(%s)" % op
            if isinstance(node.op, ast.Invert):
                return "(~(%s))" % op
            if isinstance(node.op, ast.Not):
                return "(!(%s))" % op
            self.err(node, "operador unário não suportado")

        if isinstance(node, ast.BinOp):
            if isinstance(node.op, ast.Div):
                self.err(node, "divisão '/' gera float; use '//' para divisão inteira")
            if isinstance(node.op, ast.Pow):
                self.err(node, "potência '**' não é suportada; use multiplicação ou shift")
            op_map = {
                ast.Add: "+", ast.Sub: "-", ast.Mult: "*", ast.FloorDiv: "/",
                ast.Mod: "%", ast.LShift: "<<", ast.RShift: ">>",
                ast.BitAnd: "&", ast.BitOr: "|", ast.BitXor: "^",
            }
            sym = op_map.get(type(node.op))
            if sym is None:
                self.err(node, "operador binário não suportado: %s" % type(node.op).__name__)
            return "(%s %s %s)" % (self._emit_expr(node.left), sym, self._emit_expr(node.right))

        if isinstance(node, ast.BoolOp):
            sym = " && " if isinstance(node.op, ast.And) else " || "
            return "(" + sym.join("(%s)" % self._emit_expr(v) for v in node.values) + ")"

        if isinstance(node, ast.Compare):
            op_map = {
                ast.Eq: "==", ast.NotEq: "!=", ast.Lt: "<",
                ast.LtE: "<=", ast.Gt: ">", ast.GtE: ">=",
            }
            parts = []
            left = self._emit_expr(node.left)
            for op, comp in zip(node.ops, node.comparators):
                sym = op_map.get(type(op))
                if sym is None:
                    self.err(node, "comparação não suportada: %s" % type(op).__name__)
                right = self._emit_expr(comp)
                parts.append("(%s %s %s)" % (left, sym, right))
                left = right
            return parts[0] if len(parts) == 1 else "(" + " && ".join(parts) + ")"

        if isinstance(node, ast.IfExp):
            return "((%s) ? (%s) : (%s))" % (
                self._emit_expr(node.test), self._emit_expr(node.body), self._emit_expr(node.orelse)
            )

        if isinstance(node, ast.Call):
            return self._emit_call(node)

        self.err(node, "expressão não suportada: %s" % type(node).__name__)

    def _format_c_int(self, v, node):
        if v > 0xFFFFFFFF or v < -0x80000000:
            self.err(node, "valor constante fora de 32 bits: %d" % v)
        if v > 0x7FFFFFFF:
            return "%du" % v
        if v == -0x80000000:
            return "(-2147483647 - 1)"
        return str(v)

    def _emit_call(self, node):
        if not isinstance(node.func, ast.Name):
            self.err(node, "chamada de método não suportada")
        fn = node.func.id

        # Dobramento em tempo de transpilação para helpers de ponto fixo e unidades musicais
        if fn in Q_SCALE_FUNCS or fn == "q" or fn in CONST_UNIT_FUNCS:
            try:
                val = _eval_const_call(node, self.consts, self.path)
            except _NotConst:
                if fn in Q_SCALE_FUNCS:
                    if node.keywords or len(node.args) != 1:
                        self.err(node, "%s() espera exatamente 1 argumento" % fn)
                    return "((%s) * %d)" % (self._emit_expr(node.args[0]), 1 << Q_SCALE_FUNCS[fn])
                if fn == "q":
                    bits_node = node.args[1] if len(node.args) == 2 else None
                    for kw in node.keywords:
                        if kw.arg == "bits" and bits_node is None:
                            bits_node = kw.value
                        else:
                            self.err(node, "argumento inválido em q(): %s" % kw.arg)
                    bits = 12 if bits_node is None else _const_eval_int(bits_node, self.consts, self.path)
                    if not (0 <= bits <= 30):
                        self.err(node, "bits deve estar entre 0 e 30, recebi %d" % bits)
                    return "((%s) * %d)" % (self._emit_expr(node.args[0]), 1 << bits)
                self.err(node, "%s() precisa de valor constante para ser convertido na compilação para C" % fn)
            return self._format_c_int(val, node)

        # Knobs com suporte a faixa (permite literais float constantes em knob_q12/knob_q15)
        if fn in ("knob_q12", "knob_q15"):
            if node.keywords:
                self.err(node, "argumentos nomeados não são suportados em %s()" % fn)
            bits = 12 if fn == "knob_q12" else 15
            scale = 1 << bits
            if len(node.args) == 2:
                ctx_expr = self._emit_expr(node.args[0])
                k_expr = self._emit_expr(node.args[1])
                if fn == "knob_q12":
                    return "(s32)fx_knob_q12(%s, (u32)(%s))" % (ctx_expr, k_expr)
                return "fx_knob_map(%s, (u32)(%s), 0, 32767)" % (ctx_expr, k_expr)
            if len(node.args) == 4:
                ctx_expr = self._emit_expr(node.args[0])
                k_expr = self._emit_expr(node.args[1])
                bounds = []
                for bnode in (node.args[2], node.args[3]):
                    try:
                        val = _const_eval_num(bnode, self.consts, self.path)
                        bounds.append(self._format_c_int(fixed.q(val, bits), bnode))
                    except _NotConst:
                        bounds.append("((%s) * %d)" % (self._emit_expr(bnode), scale))
                return "fx_knob_map(%s, (u32)(%s), %s, %s)" % (ctx_expr, k_expr, bounds[0], bounds[1])
            self.err(node, "%s() espera 2 ou 4 argumentos" % fn)

        if fn == "knob_snap":
            if node.keywords or len(node.args) != 4:
                self.err(node, "knob_snap() espera exatamente 4 argumentos: knob_snap(ctx, KNOB_X, lo, hi)")
            ctx_expr = self._emit_expr(node.args[0])
            idx, c_k = self._resolve_const_knob(node.args[1])
            lo_expr = self._emit_expr(node.args[2])
            hi_expr = self._emit_expr(node.args[3])
            snap_field = "_snap_" + c_k[5:].lower()
            self.state_fields[snap_field] = "u8"
            self._fn_need_st = True
            return "fx_knob_snap(%s, %s, %s, %s, &st->%s)" % (ctx_expr, c_k, lo_expr, hi_expr, snap_field)

        if fn == "knob_val":
            if node.keywords or len(node.args) != 2:
                self.err(node, "knob_val() espera exatamente 2 argumentos: knob_val(ctx, KNOB_X)")
            ctx_expr = self._emit_expr(node.args[0])
            idx, c_k = self._resolve_const_knob(node.args[1])
            if idx in self.knob_ranges:
                entry = self.knob_ranges[idx]
                if entry["unscaled_float"]:
                    self.err(
                        node,
                        "knob '%s' tem range float sem escala fixa; declare (min, max, 'q12') em KNOB_RANGES "
                        "ou use knob_q12(ctx, %s, min, max)" % (c_k[5:], c_k),
                    )
                lo_c = self._format_c_int(entry["fw_lo"], node)
                hi_c = self._format_c_int(entry["fw_hi"], node)
                if entry["scale"] == "snap":
                    snap_field = "_snap_" + c_k[5:].lower()
                    self.state_fields[snap_field] = "u8"
                    self._fn_need_st = True
                    return "fx_knob_snap(%s, %s, %s, %s, &st->%s)" % (ctx_expr, c_k, lo_c, hi_c, snap_field)
                return "fx_knob_map(%s, %s, %s, %s)" % (ctx_expr, c_k, lo_c, hi_c)
            return "(s32)%s->knob[%s]" % (ctx_expr, c_k)

        args = [self._emit_expr(a) for a in node.args]
        if node.keywords:
            self.err(node, "argumentos nomeados não são suportados no transpilador")

        def need_n(k):
            if len(args) != k:
                self.err(node, "%s() espera %d argumento(s), recebi %d" % (fn, k, len(args)))

        if fn in ("mq12", "mq15", "clamp_s"):
            need_n(2)
            return "%s(%s, %s)" % (fn, args[0], args[1])
        if fn in ("soft_clip", "s24"):
            need_n(1)
            return "%s(%s)" % (fn, args[0])
        if fn in ("abs", "fx_abs"):
            need_n(1)
            return "fx_abs(%s)" % args[0]
        if fn == "glide8":
            need_n(3)
            return "fx_glide8(%s, %s, (u32)(%s))" % (args[0], args[1], args[2])
        if fn == "sin_q12":
            need_n(1)
            return "fx_sin_q12((u32)(%s))" % args[0]
        if fn == "hann_q12":
            need_n(1)
            return "fx_hann_q12((u32)(%s))" % args[0]
        if fn == "read_delay_q4":
            need_n(4)
            return "fx_read_delay_s16_q4(%s, (u32)(%s), (u32)(%s), (u32)(%s))" % (args[0], args[1], args[2], args[3])
        if fn == "lp_next":
            need_n(3)
            return "((%s) + mq15((%s) - (%s), (%s)))" % (args[0], args[1], args[0], args[2])
        if fn == "knob_range":
            need_n(4)
            return "fx_knob_map(%s, (u32)(%s), %s, %s)" % (args[0], args[1], args[2], args[3])
        if fn == "set_led":
            need_n(4)
            return "fx_set_rgb(%s, (u8)(%s), (u8)(%s), (u8)(%s))" % (args[0], args[1], args[2], args[3])
        if fn == "set_action_rgb":
            need_n(5)
            return "fx_set_act_rgb(%s, (u32)(%s), (u8)(%s), (u8)(%s), (u8)(%s))" % (args[0], args[1], args[2], args[3], args[4])
        if fn == "set_action_led":
            need_n(4)
            if self._cur_action_idx < 0:
                self.err(node, "set_action_led() só pode ser usado dentro de uma função @action")
            return "fx_set_act_rgb(%s, %du, (u8)(%s), (u8)(%s), (u8)(%s))" % (args[0], self._cur_action_idx, args[1], args[2], args[3])
        if fn == "cdiv":
            need_n(2)
            return "((%s) / (%s))" % (args[0], args[1])
        if fn in ("u32", "s32", "s16", "u16", "u8"):
            need_n(1)
            return "(%s)(%s)" % (fn, args[0])
        if fn == "i32":
            need_n(1)
            return "(s32)(%s)" % args[0]
        if fn == "min":
            need_n(2)
            return "(((%s) < (%s)) ? (%s) : (%s))" % (args[0], args[1], args[0], args[1])
        if fn == "max":
            need_n(2)
            return "(((%s) > (%s)) ? (%s) : (%s))" % (args[0], args[1], args[0], args[1])
        if fn == "zeros":
            self.err(node, "zeros() só pode ser atribuído a st.<buffer> dentro de init()")
        # Funções auxiliares do próprio arquivo
        if any(h.name == fn for h in self.helpers):
            return "%s(%s)" % (fn, ", ".join(args))
        self.err(node, "função não suportada no firmware: %s()" % fn)

    # ------------------------------------------------------------------ emissão de comandos

    def _emit_stmt_list(self, stmts, indent="    "):
        out = []
        for s in stmts:
            out.extend(self._emit_stmt(s, indent))
        return out

    def _emit_stmt(self, stmt, indent):
        if isinstance(stmt, ast.Pass):
            return []
        if isinstance(stmt, ast.Expr):
            if isinstance(stmt.value, ast.Constant) and isinstance(stmt.value.value, str):
                return []
            return ["%s%s;" % (indent, self._emit_expr(stmt.value))]
        if isinstance(stmt, ast.Return):
            if stmt.value is None:
                return ["%sreturn;" % indent]
            return ["%sreturn %s;" % (indent, self._emit_expr(stmt.value))]
        if isinstance(stmt, ast.Break):
            return ["%sbreak;" % indent]
        if isinstance(stmt, ast.Continue):
            return ["%scontinue;" % indent]

        if isinstance(stmt, ast.AnnAssign):
            if not isinstance(stmt.target, ast.Name):
                self.err(stmt, "anotação de tipo só é suportada em variável local simples")
            tp = stmt.annotation.id if isinstance(stmt.annotation, ast.Name) else "s32"
            if tp not in VALID_TYPES:
                self.err(stmt, "tipo inválido: %s" % tp)
            self._fn_locals[stmt.target.id] = tp
            if stmt.value is None:
                return []
            return ["%s%s = %s;" % (indent, stmt.target.id, self._emit_expr(stmt.value))]

        if isinstance(stmt, ast.Assign):
            if len(stmt.targets) != 1:
                self.err(stmt, "atribuição encadeada (a = b = 0) não é suportada; separe em duas linhas")
            tgt, val = stmt.targets[0], stmt.value
            # a, b = eq_dip_lr(st, xL, xR, freq_hz, gain_db, q=2.0) -> fx_biquad em Q12
            if isinstance(tgt, ast.Tuple) and len(tgt.elts) == 2 \
                    and isinstance(val, ast.Call) and isinstance(val.func, ast.Name) and val.func.id == "eq_dip_lr":
                if len(val.args) not in (5, 6):
                    self.err(val, "eq_dip_lr() espera 5 ou 6 argumentos: (st, L, R, freq_hz, gain_db[, q])")
                bq_name = self._eq_stmt_map.get(id(stmt))
                if not bq_name:
                    self.err(stmt, "erro interno: biquad não registrado para eq_dip_lr()")
                q_node = val.args[5] if len(val.args) == 6 else None
                for kw in val.keywords:
                    if kw.arg == "q":
                        q_node = kw.value
                    elif kw.arg == "fs":
                        continue
                    else:
                        self.err(kw, "argumento nomeado não suportado em eq_dip_lr(): %s" % kw.arg)
                if q_node is None:
                    q_expr = "20u"
                elif isinstance(q_node, ast.Constant) and isinstance(q_node.value, (int, float)):
                    q_x10 = max(5, min(100, int(round(float(q_node.value) * 10.0))))
                    q_expr = "%du" % q_x10
                else:
                    q_expr = "(u32)((%s) * 10)" % self._emit_expr(q_node)
                self._fn_need_st = True
                xl_expr = self._emit_expr(val.args[1])
                xr_expr = self._emit_expr(val.args[2])
                freq_expr = self._emit_expr(val.args[3])
                gain_expr = self._emit_expr(val.args[4])
                lhs_l = self._emit_expr(tgt.elts[0])
                lhs_r = self._emit_expr(tgt.elts[1])
                for elt in tgt.elts:
                    if isinstance(elt, ast.Name) and elt.id not in self._fn_locals and elt.id not in self._fn_params:
                        self._fn_locals[elt.id] = "s32"
                return [
                    "%s{" % indent,
                    "%s    u32 _eq_f = (u32)(%s);" % (indent, freq_expr),
                    "%s    s32 _eq_g = (s32)(%s);" % (indent, gain_expr),
                    "%s    u32 _eq_q = (u32)(%s);" % (indent, q_expr),
                    "%s    u32 _eq_k = (_eq_f << 16) ^ (((u32)(_eq_g + 128) & 0xFFu) << 8) ^ _eq_q;" % indent,
                    "%s    s32 _eq_l = %s;" % (indent, xl_expr),
                    "%s    s32 _eq_r = %s;" % (indent, xr_expr),
                    "%s    if (st->%s_key != _eq_k) {" % (indent, bq_name),
                    "%s        st->%s_key = _eq_k;" % (indent, bq_name),
                    "%s        fx_biquad_peaking(&st->%s, _eq_f, _eq_g, _eq_q);" % (indent, bq_name),
                    "%s    }" % indent,
                    "%s    fx_biquad_process_lr(&st->%s, &_eq_l, &_eq_r);" % (indent, bq_name),
                    "%s    %s = _eq_l;" % (indent, lhs_l),
                    "%s    %s = _eq_r;" % (indent, lhs_r),
                    "%s}" % indent,
                ]
            # alias: st = ctx.state
            if isinstance(tgt, ast.Name) and isinstance(val, ast.Attribute) \
                    and isinstance(val.value, ast.Name) and val.value.id == self._fn_ctx_name and val.attr == "state":
                self._fn_st_alias.add(tgt.id)
                self._fn_need_st = True
                return []
            # alias: buf = st.buf
            if isinstance(tgt, ast.Name) and self._is_st_attr(val, self._fn_ctx_name, self._fn_st_alias):
                arena = self._buf_arena(val.attr)
                if arena is not None:
                    self._fn_buf_alias[tgt.id] = (arena, val.attr)
                    return []
            # st.buf = zeros(N) em init()
            if self._is_st_attr(tgt, self._fn_ctx_name, self._fn_st_alias) and _is_zeros_call(val):
                arena = self._buf_arena(tgt.attr)
                if arena is None:
                    self.err(stmt, "buffer '%s' não encontrado na RAM" % tgt.attr)
                return ["%sfx_zero(%s->%s, sizeof(%s->%s));" % (indent, arena, tgt.attr, arena, tgt.attr)]
            # Atribuição normal
            if isinstance(tgt, ast.Name):
                if tgt.id not in self._fn_locals and tgt.id not in self._fn_params:
                    self._fn_locals[tgt.id] = "u32" if self._looks_unsigned(val) else "s32"
                return ["%s%s = %s;" % (indent, tgt.id, self._emit_expr(val))]
            if isinstance(tgt, ast.Subscript):
                # Verifica se está escrevendo em buffer s16 -> cast explícito
                lhs = self._emit_expr(tgt)
                rhs = self._emit_expr(val)
                if isinstance(tgt.value, ast.Name) and tgt.value.id in self._fn_buf_alias:
                    arena, field = self._fn_buf_alias[tgt.value.id]
                    tbl = self.ram_a_fields if arena == "ram_a" else self.ram_b_fields
                    tp = tbl[field][0]
                    if tp != "s32":
                        rhs = "(%s)(%s)" % (_c_type(tp), rhs)
                elif self._is_st_attr(tgt.value, self._fn_ctx_name, self._fn_st_alias):
                    field = tgt.value.attr
                    if field in self.ram_a_fields:
                        tp = self.ram_a_fields[field][0]
                        if tp != "s32":
                            rhs = "(%s)(%s)" % (_c_type(tp), rhs)
                    elif field in self.ram_b_fields:
                        tp = self.ram_b_fields[field][0]
                        if tp != "s32":
                            rhs = "(%s)(%s)" % (_c_type(tp), rhs)
                return ["%s%s = %s;" % (indent, lhs, rhs)]
            lhs = self._emit_expr(tgt)
            rhs = self._emit_expr(val)
            # Evita warning -Wconversion se ctx.bypassed / popup_* / dbg
            if isinstance(tgt, ast.Attribute) and isinstance(tgt.value, ast.Name) and tgt.value.id == self._fn_ctx_name:
                if tgt.attr in ("bypassed", "popup_seg", "bank"):
                    rhs = "(u8)(%s)" % rhs
                elif tgt.attr == "popup_t":
                    rhs = "(u16)(%s)" % rhs
            return ["%s%s = %s;" % (indent, lhs, rhs)]

        if isinstance(stmt, ast.AugAssign):
            op_map = {
                ast.Add: "+=", ast.Sub: "-=", ast.Mult: "*=", ast.FloorDiv: "/=",
                ast.LShift: "<<=", ast.RShift: ">>=", ast.BitAnd: "&=",
                ast.BitOr: "|=", ast.BitXor: "^=",
            }
            sym = op_map.get(type(stmt.op))
            if sym is None:
                self.err(stmt, "atribuição composta não suportada: %s" % type(stmt.op).__name__)
            return ["%s%s %s %s;" % (indent, self._emit_expr(stmt.target), sym, self._emit_expr(stmt.value))]

        if isinstance(stmt, ast.If):
            cond = _strip_outer_parens(self._emit_expr(stmt.test))
            out = ["%sif (%s) {" % (indent, cond)]
            out.extend(self._emit_stmt_list(stmt.body, indent + "    "))
            cur = stmt
            while len(cur.orelse) == 1 and isinstance(cur.orelse[0], ast.If):
                cur = cur.orelse[0]
                econd = _strip_outer_parens(self._emit_expr(cur.test))
                out.append("%s} else if (%s) {" % (indent, econd))
                out.extend(self._emit_stmt_list(cur.body, indent + "    "))
            if cur.orelse:
                out.append("%s} else {" % indent)
                out.extend(self._emit_stmt_list(cur.orelse, indent + "    "))
            out.append("%s}" % indent)
            return out

        if isinstance(stmt, ast.For):
            if not (isinstance(stmt.target, ast.Name) and isinstance(stmt.iter, ast.Call)
                    and isinstance(stmt.iter.func, ast.Name) and stmt.iter.func.id == "range"):
                self.err(stmt, "loop 'for' suportado apenas na forma: for i in range(...)")
            var = stmt.target.id
            rargs = stmt.iter.args
            if len(rargs) == 1:
                start, stop, step = "0", self._emit_expr(rargs[0]), 1
            elif len(rargs) == 2:
                start, stop, step = self._emit_expr(rargs[0]), self._emit_expr(rargs[1]), 1
            elif len(rargs) == 3:
                start, stop = self._emit_expr(rargs[0]), self._emit_expr(rargs[1])
                step = _const_eval_int(rargs[2], self.consts, self.path)
            else:
                self.err(stmt, "range() deve ter 1, 2 ou 3 argumentos")
            is_n_loop = (len(rargs) == 1 and isinstance(rargs[0], ast.Name)
                         and rargs[0].id in (self._fn_n_name, "num_frames") and self._fn_n_name != "")
            if var not in self._fn_locals and var not in self._fn_params:
                self._fn_locals[var] = "u32" if is_n_loop else "s32"
            if step == 1:
                hdr = "%sfor (%s = %s; %s < %s; %s++) {" % (indent, var, start, var, stop, var)
            elif step > 0:
                hdr = "%sfor (%s = %s; %s < %s; %s += %d) {" % (indent, var, start, var, stop, var, step)
            elif step < 0:
                hdr = "%sfor (%s = %s; %s > %s; %s -= %d) {" % (indent, var, start, var, stop, var, -step)
            else:
                self.err(stmt, "passo de range() não pode ser 0")
            out = [hdr]
            out.extend(self._emit_stmt_list(stmt.body, indent + "    "))
            out.append("%s}" % indent)
            return out

        if isinstance(stmt, ast.While):
            out = ["%swhile (%s) {" % (indent, _strip_outer_parens(self._emit_expr(stmt.test)))]
            out.extend(self._emit_stmt_list(stmt.body, indent + "    "))
            out.append("%s}" % indent)
            return out

        self.err(stmt, "comando não suportado: %s" % type(stmt).__name__)

    def _emit_function(self, fn, sig, params, is_init=False, is_process=False):
        self._fn_st_alias = set()
        self._fn_buf_alias = {}
        self._fn_locals = {}
        self._fn_params = dict(params)
        self._fn_used = set()
        self._fn_need_st = False
        self._fn_need_ra = False
        self._fn_need_rb = False
        self._in_init = is_init
        arg_names = [a.arg for a in fn.args.args]
        self._fn_ctx_name = arg_names[0] if (not is_process and arg_names) else (arg_names[0] if arg_names else "ctx")
        self._fn_l_name = arg_names[1] if (is_process and len(arg_names) >= 2) else ""
        self._fn_r_name = arg_names[2] if (is_process and len(arg_names) >= 3) else ""
        self._fn_n_name = arg_names[3] if (is_process and len(arg_names) >= 4) else ""

        # Se for init(), pré-marca zeragem de buffers RAM_A/RAM_B declarados explicitamente
        body_lines = self._emit_stmt_list(fn.body, "    ")
        header_lines = [sig, "{"]

        if self._fn_need_st or (is_init and self.state_fields):
            if self.state_fields:
                header_lines.append("    struct %s_state *st = (struct %s_state *)%s->state;" % (self.name, self.name, self._fn_ctx_name))
                self._fn_used.add(self._fn_ctx_name)
        if self._fn_need_ra or (is_init and self.ram_a_fields):
            if self.ram_a_fields:
                header_lines.append("    struct %s_ram_a *ram_a = (struct %s_ram_a *)%s->ram_a;" % (self.name, self.name, self._fn_ctx_name))
                self._fn_used.add(self._fn_ctx_name)
        if self._fn_need_rb or (is_init and self.ram_b_fields):
            if self.ram_b_fields:
                header_lines.append("    struct %s_ram_b *ram_b = (struct %s_ram_b *)%s->ram_b;" % (self.name, self.name, self._fn_ctx_name))
                self._fn_used.add(self._fn_ctx_name)

        # Declaração de variáveis locais no topo (C89/C99 limpo)
        for var, tp in sorted(self._fn_locals.items()):
            header_lines.append("    %s %s = 0;" % (_c_type(tp), var))

        # Evita warnings -Wunused-parameter
        for pname in params:
            if pname not in self._fn_used:
                header_lines.append("    (void)%s;" % pname)

        # Em init(), garante que qualquer buffer RAM_A/RAM_B não zerado explicitamente seja zerado
        if is_init:
            joined = "\n".join(body_lines)
            for field in self.ram_a_fields:
                if ("fx_zero(ram_a->%s" % field) not in joined:
                    header_lines.append("    fx_zero(ram_a->%s, sizeof(ram_a->%s));" % (field, field))
            for field in self.ram_b_fields:
                if ("fx_zero(ram_b->%s" % field) not in joined:
                    header_lines.append("    fx_zero(ram_b->%s, sizeof(ram_b->%s));" % (field, field))

        # Silencia warnings de st/ram não usados se apenas declarados
        if is_init and self.state_fields and not any("st->" in l for l in body_lines):
            header_lines.append("    (void)st;")

        return "\n".join(header_lines + body_lines + ["}"])

    # ------------------------------------------------------------------ saída .h / .c

    def render(self):
        self.collect_module()
        knobs_expr = " | ".join("KNOB_BIT(%s)" % k for k in self.knobs) if self.knobs else "0u"
        rel = self.path.name
        try:
            rel = self.path.relative_to(project.ROOT).as_posix()
        except ValueError:
            pass

        h_lines = [
            "/* SPDX-License-Identifier: GPL-3.0-only",
            " * %s%s by tgfx.py" % (GENERATED_TAG, rel),
            " * Do not edit manually; edit the .py file and run `python tgfx.py build`.",
        ]
        if self.knob_labels:
            h_lines.append(" *")
            h_lines.append(" * Mapa de knobs:")
            ordered = list(self.knobs) + [k for k in self.knob_labels if k not in self.knobs]
            for k in ordered:
                if k in self.knob_labels:
                    safe_lbl = self.knob_labels[k].replace("/*", "/ *").replace("*/", "* /")
                    h_lines.append(" *   - %s : %s" % (k, safe_lbl))
        h_lines.extend([
            " */",
            "#ifndef %s_H" % self.NAME,
            "#define %s_H" % self.NAME,
            "",
            '#include "../fx_api.h"',
            "",
            "#define %s_RAM_A_BYTES %du" % (self.NAME, self.ram_a_bytes),
            "#define %s_RAM_B_BYTES %du" % (self.NAME, self.ram_b_bytes),
            "#define %s_KNOBS ( %s )" % (self.NAME, knobs_expr),
            "",
        ])
        if self.actions:
            h_lines.append("#define %s_ACTIONS(X) \\" % self.NAME)
            for i, (act_id, act_label, _fn) in enumerate(self.actions):
                safe_lbl = act_label.replace("\\", "\\\\").replace('"', '\\"')
                cont = " \\" if i + 1 < len(self.actions) else ""
                h_lines.append('    X(%s, "%s", %s_act_%s)%s' % (act_id, safe_lbl, self.name, act_id, cont))
            h_lines.append("")
        h_lines.extend([
            "void %s_init(struct fx_ctx *ctx);" % self.name,
            "void %s_control(struct fx_ctx *ctx);" % self.name,
            "void %s_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames);" % self.name,
        ])
        for act_id, _lbl, _fn in self.actions:
            h_lines.append("void %s_act_%s(struct fx_ctx *ctx);" % (self.name, act_id))
        h_lines.extend([
            "",
            "#endif",
            "",
        ])

        c_lines = [
            "/* SPDX-License-Identifier: GPL-3.0-only",
            " * %s%s by tgfx.py" % (GENERATED_TAG, rel),
            " * Do not edit manually; edit the .py file and run `python tgfx.py build`.",
            " */",
            '#include "%s.h"' % self.name,
            '#include "../fx_dsp.h"',
            "",
        ]

        if self.const_exprs:
            for k, v in self.const_exprs:
                c_lines.append("#define %s (%s)" % (k, v))
            c_lines.append("")

        if self.tables:
            for k, tp, items in self.tables:
                vals = ", ".join(str(x) for x in items)
                c_lines.append("static const %s %s[%d] = { %s };" % (_c_type(tp), k, len(items), vals))
            c_lines.append("")

        if self.state_fields or self.biquad_fields:
            c_lines.append("struct %s_state {" % self.name)
            for field, tp in self.state_fields.items():
                c_lines.append("    %s %s;" % (_c_type(tp), field))
            for bq_name in self.biquad_fields:
                c_lines.append("    struct fx_biquad %s;" % bq_name)
            c_lines.append("};")
            c_lines.append("typedef char %s_state_fits[(sizeof(struct %s_state) <= FX_STATE_SIZE) ? 1 : -1];"
                           % (self.name, self.name))
            c_lines.append("")

        if self.ram_a_fields:
            c_lines.append("struct %s_ram_a {" % self.name)
            for field, (tp, cnt) in self.ram_a_fields.items():
                c_lines.append("    %s %s[%d];" % (_c_type(tp), field, cnt))
            c_lines.append("};")
            c_lines.append("typedef char %s_ram_a_fits[(sizeof(struct %s_ram_a) <= FX_RAM_A_SIZE) ? 1 : -1];"
                           % (self.name, self.name))
            c_lines.append("")

        if self.ram_b_fields:
            c_lines.append("struct %s_ram_b {" % self.name)
            for field, (tp, cnt) in self.ram_b_fields.items():
                c_lines.append("    %s %s[%d];" % (_c_type(tp), field, cnt))
            c_lines.append("};")
            c_lines.append("typedef char %s_ram_b_fits[(sizeof(struct %s_ram_b) <= FX_RAM_B_SIZE) ? 1 : -1];"
                           % (self.name, self.name))
            c_lines.append("")

        # Funções auxiliares
        for hfn in self.helpers:
            ret_tp = "s32"
            if isinstance(hfn.returns, ast.Name) and hfn.returns.id in VALID_TYPES:
                ret_tp = hfn.returns.id
            pdict = {}
            psig = []
            for a in hfn.args.args:
                pt = a.annotation.id if (isinstance(a.annotation, ast.Name) and a.annotation.id in VALID_TYPES) else "s32"
                pdict[a.arg] = pt
                psig.append("%s %s" % (_c_type(pt), a.arg))
            sig = "static inline %s %s(%s)" % (_c_type(ret_tp), hfn.name, ", ".join(psig))
            c_lines.append(self._emit_function(hfn, sig, pdict))
            c_lines.append("")

        # Callbacks obrigatórios/opcionais
        if "init" in self.callbacks:
            ctx_p = self.callbacks["init"].args.args[0].arg if self.callbacks["init"].args.args else "ctx"
            c_lines.append(self._emit_function(
                self.callbacks["init"], "void %s_init(struct fx_ctx *%s)" % (self.name, ctx_p),
                {ctx_p: "s32"}, is_init=True))
        else:
            c_lines.append("void %s_init(struct fx_ctx *ctx)\n{" % self.name)
            if self.ram_a_fields:
                c_lines.append("    struct %s_ram_a *ram_a = (struct %s_ram_a *)ctx->ram_a;" % (self.name, self.name))
                for field in self.ram_a_fields:
                    c_lines.append("    fx_zero(ram_a->%s, sizeof(ram_a->%s));" % (field, field))
            if self.ram_b_fields:
                c_lines.append("    struct %s_ram_b *ram_b = (struct %s_ram_b *)ctx->ram_b;" % (self.name, self.name))
                for field in self.ram_b_fields:
                    c_lines.append("    fx_zero(ram_b->%s, sizeof(ram_b->%s));" % (field, field))
            if not self.ram_a_fields and not self.ram_b_fields:
                c_lines.append("    (void)ctx;")
            c_lines.append("}")
        c_lines.append("")

        if "control" in self.callbacks:
            ctx_p = self.callbacks["control"].args.args[0].arg if self.callbacks["control"].args.args else "ctx"
            c_lines.append(self._emit_function(
                self.callbacks["control"], "void %s_control(struct fx_ctx *%s)" % (self.name, ctx_p),
                {ctx_p: "s32"}))
        else:
            c_lines.append("void %s_control(struct fx_ctx *ctx)\n{\n    (void)ctx;\n}" % self.name)
        c_lines.append("")

        proc = self.callbacks["process"]
        ctx_p = proc.args.args[0].arg if proc.args.args else "ctx"
        c_lines.append(self._emit_function(
            proc,
            "void %s_process(struct fx_ctx *%s, s32 *left_buf, s32 *right_buf, u32 num_frames)" % (self.name, ctx_p),
            {ctx_p: "s32", "left_buf": "s32", "right_buf": "s32", "num_frames": "u32"},
            is_process=True))
        c_lines.append("")

        for idx, (act_id, _lbl, fn) in enumerate(self.actions):
            ctx_p = fn.args.args[0].arg if fn.args.args else "ctx"
            self._cur_action_idx = idx
            try:
                c_lines.append(self._emit_function(
                    fn, "void %s_act_%s(struct fx_ctx *%s)" % (self.name, act_id, ctx_p),
                    {ctx_p: "s32"}))
            finally:
                self._cur_action_idx = -1
            c_lines.append("")

        return "\n".join(h_lines), "\n".join(c_lines)


def transpile_file(py_path, write=True):
    """Transpila um arquivo Python de efeito para firmware/slots/<nome>.{h,c}."""
    py_path = Path(py_path)
    if not py_path.exists():
        raise TranspileError("arquivo não encontrado: %s" % py_path)
    src = py_path.read_text(encoding="utf-8")
    tr = _SlotTranspiler(py_path, src)
    h_text, c_text = tr.render()

    h_out = project.SLOTS / (tr.name + ".h")
    c_out = project.SLOTS / (tr.name + ".c")

    if write:
        # Nunca sobrescreve arquivos C escritos à mão (como posthaze.c e harmonist.c)
        for target in (h_out, c_out):
            if target.exists():
                existing = target.read_text(encoding="utf-8")
                if GENERATED_TAG not in existing:
                    raise TranspileError(
                        "%s foi escrito à mão e não será sobrescrito pelo transpilador Python" % target)
        project.SLOTS.mkdir(parents=True, exist_ok=True)
        h_out.write_text(h_text, encoding="utf-8", newline="\n")
        c_out.write_text(c_text, encoding="utf-8", newline="\n")
    return h_out, c_out, tr


def transpile_all(write=True):
    """Transpila todos os arquivos slots_py/*.py (exceto os iniciados por '_')."""
    results = []
    if not project.SLOTS_PY.is_dir():
        return results
    for py_file in sorted(project.SLOTS_PY.glob("*.py")):
        if py_file.name.startswith("_"):
            continue
        results.append(transpile_file(py_file, write=write))
    return results

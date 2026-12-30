#!/usr/bin/env python3
"""Génère pkg/app/tokens.blood et native/plume_tokens.h.

Aucune couleur, taille ou espacement n'est écrit à la main dans l'application :
tout passe par ce fichier généré. Le résultat est déterministe.
Les couleurs de l'interface viennent de design/plume-ui.json, qui référence
design/stack-ui/tokens.json pour les primitives Stack UI.
"""
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "design" / "stack-ui" / "tokens.json"
UI_SRC = ROOT / "design" / "plume-ui.json"
OUT = ROOT / "pkg" / "app" / "tokens.blood"
NATIVE_OUT = ROOT / "native" / "plume_tokens.h"

IDENT = re.compile(r"[^a-zA-Z0-9]+")


def ident(name: str) -> str:
    return IDENT.sub("_", name).strip("_").upper()


def parse_color(value: str):
    value = value.strip()
    if value.startswith("#"):
        h = value[1:]
        if len(h) == 3:
            h = "".join(c * 2 for c in h)
        if len(h) == 6:
            h += "ff"
        if len(h) != 8:
            raise ValueError(value)
        r = int(h[0:2], 16)
        g = int(h[2:4], 16)
        b = int(h[4:6], 16)
        a = int(h[6:8], 16) / 255.0
        return r, g, b, a
    m = re.match(r"rgba?\(([^)]+)\)", value)
    if m:
        parts = [p.strip() for p in m.group(1).split(",")]
        r, g, b = (int(parts[i]) for i in range(3))
        a = float(parts[3]) if len(parts) > 3 else 1.0
        return r, g, b, a
    raise ValueError(value)


def blood_f32(v) -> str:
    s = f"{float(v):.4f}".rstrip("0")
    if s.endswith("."):
        s += "0"
    return s


def main():
    data = json.loads(SRC.read_text())
    ui = json.loads(UI_SRC.read_text())
    tokens = {t["name"]: t["value"] for t in data["color"]["tokens"]}

    def resolve(name: str, theme: str) -> str:
        v = tokens[name]
        if isinstance(v, dict):
            v = v[theme]
        while isinstance(v, str) and v.startswith("{") and v.endswith("}"):
            ref = v[1:-1]
            if ref not in tokens:
                raise ValueError(f"référence inconnue dans tokens.json : {ref}")
            rv = tokens[ref]
            v = rv[theme] if isinstance(rv, dict) else rv
        return v

    def resolve_ui(name: str, value, theme: str) -> str:
        if not isinstance(value, dict) or theme not in value:
            raise ValueError(f"plume-ui.json : {name} doit avoir light et dark")
        v = value[theme]
        while isinstance(v, str) and v.startswith("{") and v.endswith("}"):
            ref = v[1:-1]
            if ref not in tokens:
                raise ValueError(f"plume-ui.json : référence inconnue {ref} dans {name}")
            rv = tokens[ref]
            v = rv[theme] if isinstance(rv, dict) else rv
        return v

    lines = [
        "// Généré par tools/gen_tokens.py depuis design/stack-ui/tokens.json et design/plume-ui.json.",
        "// Ne pas modifier à la main.",
        "namespace tokens",
        "",
        "pub struct Palette {",
    ]
    # Les anciens noms restent générés jusqu'à la fin du lot 3, où ils sont retirés.
    semantic = [
        "background", "foreground", "card", "card-foreground", "muted", "muted-foreground",
        "border", "input", "primary", "primary-foreground", "accent", "accent-foreground",
        "success", "success-surface", "warning", "warning-surface", "destructive",
        "destructive-surface", "info", "focus", "overlay",
        "button-primary-bg", "button-primary-bg-hover", "button-primary-text",
        "button-secondary-bg", "button-secondary-bg-hover", "button-danger-bg",
        "button-danger-bg-hover", "button-danger-text", "switch-bg-off",
        "field-bg", "field-bg-hover", "field-bg-focus",
    ]
    seen = {ident(name).lower() for name in semantic}
    ui_colors = []
    for name, value in ui["color"].items():
        key = ident(name).lower()
        if key in seen:
            raise SystemExit(f"plume-ui.json : le nom {name} existe déjà dans Palette")
        seen.add(key)
        for theme in ("light", "dark"):
            raw = resolve_ui(name, value, theme)
            try:
                _, _, _, alpha = parse_color(raw)
            except ValueError as err:
                raise SystemExit(f"plume-ui.json : couleur invalide pour {name} ({theme}) : {raw}") from err
            if abs(alpha - 1.0) > 1e-9:
                raise SystemExit(f"plume-ui.json : la couleur {name} ({theme}) n'est pas opaque : {raw}")
        ui_colors.append((name, key))
    all_colors = [(name, ident(name).lower()) for name in semantic] + ui_colors
    for _, key in all_colors:
        lines.append(f"    pub {key}: ui.Color")
    lines.append("}")
    lines.append("")

    def emit_color(theme: str, name: str, key: str):
        if name in ui["color"]:
            raw = resolve_ui(name, ui["color"][name], theme)
        else:
            raw = resolve(name, theme)
        r, g, b, a = parse_color(raw)
        return (
            f"pub fn {theme}_{key}() -> ui.Color "
            f"{{ ui.Color.from_rgb(0x{r:02x}{g:02x}{b:02x}u32, {a:.6f}) }}"
        )

    for theme in ("light", "dark"):
        for name, key in all_colors:
            lines.append(emit_color(theme, name, key))
        for name in ("chrome", "outline"):
            raw = resolve_ui(name, ui["color"][name], theme)
            r, g, b, _ = parse_color(raw)
            key = ident(name).lower()
            lines.append(f"pub fn {theme}_{key}_packed() -> u32 {{ 0x{r:02x}{g:02x}{b:02x}u32 }}")
        lines.append("")
    for theme in ("light", "dark"):
        lines.append(f"pub fn palette_{theme}() -> Palette {{")
        lines.append("    Palette {")
        for _, key in all_colors:
            lines.append(f"        {key}: {theme}_{key}(),")
        lines.append("    }")
        lines.append("}")
        lines.append("")

    # Primitives also exposed for the icon and the Dock tile.
    for name, value in tokens.items():
        if isinstance(value, str):
            r, g, b, a = parse_color(value)
            lines.append(
                f"pub const RAW_{ident(name)}: u64 = 0x{r:02x}{g:02x}{b:02x}{int(round(a * 255)):02x}u64"
            )
    lines.append("")

    for group in data["spacing"]["tokens"]:
        v = float(group["value"].replace("px", ""))
        lines.append(f"pub const SPACE_{ident(group['name'].removeprefix('space-'))}: f32 = {v:.1f}")
    for group in data["radius"]["tokens"]:
        v = float(group["value"].replace("px", ""))
        lines.append(f"pub const RADIUS_{ident(group['name'])}: f32 = {v:.1f}")
    for group in data["layout"]["tokens"]:
        if group["value"].endswith("px"):
            v = float(group["value"].replace("px", ""))
            lines.append(f"pub const LAYOUT_{ident(group['name'])}: f32 = {v:.1f}")
    for group in data["opacity"]["tokens"]:
        v = float(group["value"])
        lines.append(f"pub const OPACITY_{ident(group['name'])}: f32 = {v:.3f}")
    for group in data["type"]["groups"]:
        for style in group["styles"]:
            size = float(style["fontSize"].replace("px", ""))
            line_height = float(style["lineHeight"])
            weight = int(style["fontWeight"])
            name = ident(style["name"])
            lines.append(f"pub const TYPE_{name}_SIZE: f32 = {size:.1f}")
            lines.append(f"pub const TYPE_{name}_LINE: f32 = {line_height:.2f}")
            lines.append(f"pub const TYPE_{name}_WEIGHT: u64 = {weight}u64")
    lines.append("")
    lines.append("// Styles de texte de l'interface, depuis design/plume-ui.json.")
    for name, style in ui["type"].items():
        key = ident(name)
        size = float(style["size"])
        weight = int(style["weight"])
        line_height = float(style["line"])
        spacing = float(style.get("spacing", 0.0))
        lines.append(f"pub const STYLE_{key}_SIZE: f32 = {blood_f32(size)}")
        lines.append(f"pub const STYLE_{key}_LINE: f32 = {blood_f32(line_height)}")
        lines.append(f"pub const STYLE_{key}_WEIGHT: u64 = {weight}u64")
        lines.append(f"pub const STYLE_{key}_SPACING: f32 = {blood_f32(spacing)}")
    lines.append("")
    lines.append("pub fn weight_face(weight: u64) -> u8 {")
    lines.append("    if weight >= 700u64 { ui.FACE_BOLD } else if weight >= 600u64 { ui.FACE_SEMIBOLD } else if weight >= 500u64 { ui.FACE_MEDIUM } else { ui.FACE_REGULAR }")
    lines.append("}")
    lines.append("")
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text("\n".join(lines) + "\n")

    # Couleurs de la pastille de dictée pour les helpers natifs (mêmes valeurs dans les deux thèmes).
    def rgb(hex_name: str) -> str:
        r, g, b, _ = parse_color(resolve(hex_name, "light"))
        return f"0x{r:02x}{g:02x}{b:02x}u"

    native_lines = [
        "/* Généré par tools/gen_tokens.py depuis design/stack-ui/tokens.json. Ne pas modifier à la main. */",
        "#ifndef PLUME_TOKENS_H",
        "#define PLUME_TOKENS_H",
        f"#define PLUME_PILL_BG {rgb('gray-900')}",
        f"#define PLUME_PILL_BORDER {rgb('gray-700')}",
        f"#define PLUME_PILL_CONTENT {rgb('gray-150')}",
        "#endif",
        "",
    ]
    NATIVE_OUT.parent.mkdir(parents=True, exist_ok=True)
    NATIVE_OUT.write_text("\n".join(native_lines))


if __name__ == "__main__":
    main()

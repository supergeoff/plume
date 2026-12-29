#!/usr/bin/env python3
"""Génère pkg/app/tokens.blood depuis design/stack-ui/tokens.json.

Aucune couleur, taille ou espacement n'est écrit à la main dans l'application :
tout passe par ce fichier généré. Le résultat est déterministe.
"""
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "design" / "stack-ui" / "tokens.json"
OUT = ROOT / "pkg" / "app" / "tokens.blood"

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


def main():
    data = json.loads(SRC.read_text())
    tokens = {t["name"]: t["value"] for t in data["color"]["tokens"]}

    def resolve(name: str, theme: str) -> str:
        v = tokens[name]
        if isinstance(v, dict):
            v = v[theme]
        while isinstance(v, str) and v.startswith("{") and v.endswith("}"):
            ref = v[1:-1]
            rv = tokens[ref]
            v = rv[theme] if isinstance(rv, dict) else rv
        return v

    lines = [
        "// Généré par tools/gen_tokens.py depuis design/stack-ui/tokens.json.",
        "// Ne pas modifier à la main.",
        "namespace tokens",
        "",
        "pub struct Palette {",
    ]
    semantic = [
        "background", "foreground", "card", "card-foreground", "muted", "muted-foreground",
        "border", "input", "primary", "primary-foreground", "accent", "accent-foreground",
        "success", "success-surface", "warning", "warning-surface", "destructive",
        "destructive-surface", "info", "info-surface", "focus", "overlay",
        "button-primary-bg", "button-primary-bg-hover", "button-primary-text",
        "button-secondary-bg", "button-secondary-bg-hover", "button-danger-bg",
        "button-danger-bg-hover", "button-danger-text", "switch-bg-off",
        "field-bg", "field-bg-hover", "field-bg-focus",
    ]
    for name in semantic:
        lines.append(f"    pub {ident(name).lower()}: ui.Color")
    lines.append("}")
    lines.append("")
    for theme in ("light", "dark"):
        for name in semantic:
            r, g, b, a = parse_color(resolve(name, theme))
            lines.append(
                f"pub fn {theme}_{ident(name).lower()}() -> ui.Color {{ ui.Color.from_rgb(0x{r:02x}{g:02x}{b:02x}u32, {a:.6f}) }}"
            )
        lines.append("")
    for theme in ("light", "dark"):
        lines.append(f"pub fn palette_{theme}() -> Palette {{")
        lines.append("    Palette {")
        for name in semantic:
            lines.append(f"        {ident(name).lower()}: {theme}_{ident(name).lower()}(),")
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
    lines.append("pub fn weight_face(weight: u64) -> u8 {")
    lines.append("    if weight >= 700u64 { ui.FACE_BOLD } else if weight >= 600u64 { ui.FACE_SEMIBOLD } else if weight >= 500u64 { ui.FACE_MEDIUM } else { ui.FACE_REGULAR }")
    lines.append("}")
    lines.append("")
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()

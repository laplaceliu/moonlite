#!/usr/bin/env python3
"""Embed MoonLite WebGL2 GLSL ES 3.00 shaders into a C++ header."""
import argparse
import os


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--shader-dir", required=True)
    p.add_argument("--out-header", required=True)
    args = p.parse_args()

    os.makedirs(os.path.dirname(args.out_header), exist_ok=True)

    specs = [
        ("kPbrForwardLiteGlslVs", "pbr_forward_lite.vert"),
        ("kPbrForwardLiteGlslFs", "pbr_forward_lite.frag"),
        ("kPostFxLiteGlslVs", "post_fx_lite.vert"),
        ("kPostFxLiteGlslFs", "post_fx_lite.frag"),
        ("kUiOverlayGlslVs", "ui_overlay.vert"),
        ("kUiOverlayGlslFs", "ui_overlay.frag"),
        ("kSkyboxGlslVs", "skybox.vert"),
        ("kSkyboxGlslFs", "skybox.frag"),
        ("kObjectIdPickGlslVs", "object_id_pick.vert"),
        ("kObjectIdPickGlslFs", "object_id_pick.frag"),
        ("kEditorGizmoGlslVs", "editor_gizmo.vert"),
        ("kEditorGizmoGlslFs", "editor_gizmo.frag"),
    ]

    lines = [
        "#pragma once",
        "// Auto-generated from engine/render/shaders/webgl2/*.{vert,frag}",
        "namespace moonlite::render::webgl2_shaders {",
        "",
    ]

    for var_name, fname in specs:
        fpath = os.path.join(args.shader_dir, fname)
        with open(fpath, "r", encoding="utf-8") as f:
            src = f.read()
        lines.append(f'inline constexpr const char* {var_name} = R"ML_GLSL({src})ML_GLSL";')
        lines.append("")

    lines.append("} // namespace moonlite::render::webgl2_shaders")
    lines.append("")

    with open(args.out_header, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))


if __name__ == "__main__":
    main()

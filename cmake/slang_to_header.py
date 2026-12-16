#!/usr/bin/env python3
"""Compile MoonLite .slang shaders to WGSL + reflection JSON and emit a C++ header."""
import argparse
import os
import subprocess
import sys

def compile_slang(slangc, src, entry, out_wgsl, out_json):
    cmd = [slangc, src, "-target", "wgsl", "-matrix-layout-column-major"]
    if entry:
        cmd.extend(["-entry", entry])
    cmd.extend(["-o", out_wgsl, "-reflection-json", out_json])
    subprocess.run(cmd, check=True)
    with open(out_wgsl, "r", encoding="utf-8") as f:
        return f.read()

def main():
    p = argparse.ArgumentParser()
    p.add_argument("--slangc", required=True)
    p.add_argument("--shader-dir", required=True)
    p.add_argument("--out-dir", required=True)
    p.add_argument("--out-header", required=True)
    args = p.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    os.makedirs(os.path.dirname(args.out_header), exist_ok=True)

    specs = [
        ("kGpuCullWgsl", os.path.join(args.shader_dir, "gpu_cull.slang"), "cs_main", "gpu_cull"),
        ("kClusterLightWgsl", os.path.join(args.shader_dir, "cluster_light.slang"), "cs_main", "cluster_light"),
        ("kDepthPrepassWgsl", os.path.join(args.shader_dir, "depth_prepass.slang"), "vs_main", "depth_prepass"),
        ("kHizDownsampleWgsl", os.path.join(args.shader_dir, "hiz_downsample.slang"), "cs_main", "hiz_downsample"),
        ("kPbrForwardWgsl", os.path.join(args.shader_dir, "pbr_forward.slang"), None, "pbr_forward"),
        ("kPbrForwardLiteWgsl", os.path.join(args.shader_dir, "pbr_forward_lite.slang"), None, "pbr_forward_lite"),
        ("kPostFxWgsl", os.path.join(args.shader_dir, "post_fx.slang"), None, "post_fx"),
        ("kUiOverlayWgsl", os.path.join(args.shader_dir, "ui_overlay.slang"), None, "ui_overlay"),
        ("kObjectIdPickWgsl", os.path.join(args.shader_dir, "object_id_pick.slang"), None, "object_id_pick"),
        ("kEditorGizmoWgsl", os.path.join(args.shader_dir, "editor_gizmo.slang"), None, "editor_gizmo"),
        ("kGpuParticlesSimWgsl", os.path.join(args.shader_dir, "gpu_particles_sim.slang"), "cs_main", "gpu_particles_sim"),
        ("kGpuParticlesRenderWgsl", os.path.join(args.shader_dir, "gpu_particles_render.slang"), None, "gpu_particles_render"),
        ("kGpuSwarmSimWgsl", os.path.join(args.shader_dir, "gpu_swarm_sim.slang"), "cs_main", "gpu_swarm_sim"),
        ("kGpuSwarmRenderWgsl", os.path.join(args.shader_dir, "gpu_swarm_render.slang"), None, "gpu_swarm_render"),
        ("kGpuBulletsSimWgsl", os.path.join(args.shader_dir, "gpu_bullets_sim.slang"), "cs_main", "gpu_bullets_sim"),
        ("kGpuBulletsRenderWgsl", os.path.join(args.shader_dir, "gpu_bullets_render.slang"), None, "gpu_bullets_render"),
        ("kSkyboxWgsl", os.path.join(args.shader_dir, "skybox.slang"), None, "skybox"),
        ("kGpuTerrainWgsl", os.path.join(args.shader_dir, "gpu_terrain.slang"), None, "gpu_terrain"),
        ("kGpuTerrainLiteWgsl", os.path.join(args.shader_dir, "gpu_terrain_lite.slang"), None, "gpu_terrain_lite"),
        ("kGpuWaterWgsl", os.path.join(args.shader_dir, "gpu_water.slang"), None, "gpu_water"),
        ("kGpuWaterLiteWgsl", os.path.join(args.shader_dir, "gpu_water_lite.slang"), None, "gpu_water_lite"),
        ("kGpuFoliageCullWgsl", os.path.join(args.shader_dir, "gpu_foliage_cull.slang"), "cs_main", "gpu_foliage_cull"),
        ("kGpuFoliageRenderWgsl", os.path.join(args.shader_dir, "gpu_foliage_render.slang"), None, "gpu_foliage_render"),
        ("kGpuAtmosphereCloudsWgsl", os.path.join(args.shader_dir, "gpu_atmosphere_clouds.slang"), None, "gpu_atmosphere_clouds"),
        ("kGpuClothSimWgsl", os.path.join(args.shader_dir, "gpu_cloth_sim.slang"), "cs_main", "gpu_cloth_sim"),
        ("kGpuClothRenderWgsl", os.path.join(args.shader_dir, "gpu_cloth_render.slang"), None, "gpu_cloth_render"),
    ]

    lines = [
        "#pragma once",
        "// Auto-generated from .slang sources via slangc (-target wgsl)",
        "namespace moonlite::render::shaders {",
        "",
    ]

    for var_name, src, entry, base in specs:
        wgsl_path = os.path.join(args.out_dir, base + ".wgsl")
        json_path = os.path.join(args.out_dir, base + ".reflection.json")
        wgsl = compile_slang(args.slangc, src, entry, wgsl_path, json_path)
        lines.append(f'inline constexpr const char* {var_name} = R"ML_WGSL({wgsl})ML_WGSL";')
        lines.append("")

    lines.append("} // namespace moonlite::render::shaders")
    lines.append("")

    with open(args.out_header, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))

if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""生成含本插件源的 OBS 场景集合（便携模式测试用）。

用法:
    python tests/make-test-scene.py <输出路径.json> [--process EXE]... [--allow-tool-windows] [--keep-running-when-hidden]

示例:
    python tests/make-test-scene.py "<OBS>/config/obs-studio/basic/scenes/ssf-test.json" \
        --process platformprocess.exe --allow-tool-windows
"""

import json
import os
import sys
import uuid


def item(name, source_uuid, item_id):
    return {
        "name": name,
        "source_uuid": source_uuid,
        "visible": True,
        "locked": False,
        "rot": 0.0,
        "scale_ref": {"x": 1920.0, "y": 1080.0},
        "align": 5,
        "bounds_type": 0,
        "bounds_align": 0,
        "bounds_crop": False,
        "crop_left": 0,
        "crop_top": 0,
        "crop_right": 0,
        "crop_bottom": 0,
        "id": item_id,
        "pos": {"x": 0.0, "y": 0.0},
        "pos_rel": {"x": 0.0, "y": 0.0},
        "scale": {"x": 1.0, "y": 1.0},
        "scale_rel": {"x": 1.0, "y": 1.0},
        "bounds": {"x": 0.0, "y": 0.0},
        "bounds_rel": {"x": 0.0, "y": 0.0},
        "scale_filter": "bicubic",
        "blend_method": "default",
        "blend_type": "normal",
        "show_transition": {"duration": 0},
        "hide_transition": {"duration": 0},
        "private_settings": {},
    }


def common(name, uid, source_id):
    return {
        "prev_ver": 503319296,
        "name": name,
        "uuid": uid,
        "id": source_id,
        "versioned_id": source_id,
        "settings": {},
        "mixers": 255,
        "sync": 0,
        "flags": 0,
        "volume": 1.0,
        "balance": 0.5,
        "enabled": True,
        "muted": False,
        "hotkeys": {},
        "deinterlace_mode": 0,
        "deinterlace_field_order": 0,
        "monitoring_type": 0,
        "monitoring_enabled": False,
        "private_settings": {},
    }


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1

    out = sys.argv[1]
    argv = sys.argv[2:]

    processes = []
    allow_tool_windows = False
    pause_when_hidden = True

    i = 0
    while i < len(argv):
        arg = argv[i]
        if arg == "--process" and i + 1 < len(argv):
            processes.append(argv[i + 1])
            i += 2
        elif arg == "--allow-tool-windows":
            allow_tool_windows = True
            i += 1
        elif arg == "--keep-running-when-hidden":
            pause_when_hidden = False
            i += 1
        else:
            print("未知参数:", arg)
            return 1

    source_uuid = str(uuid.uuid4())
    scene_uuid = str(uuid.uuid4())

    scene = common("SSF 测试场景", scene_uuid, "scene")
    scene["settings"] = {
        "custom_size": False,
        "id_counter": 1,
        "items": [item("SSF Test", source_uuid, 1)],
    }
    scene["canvas_uuid"] = ""

    src = common("SSF Test", source_uuid, "selective_fullscreen_plus")
    src["settings"] = {
        "monitor": "",
        "process_list": [{"value": p} for p in processes],
        "allow_tool_windows": allow_tool_windows,
        "match_full_path": False,
        "cursor": True,
        "pause_when_hidden": pause_when_hidden,
        "scaled_layout": False,
        "shrink_oversized": True,
        "target_width": 0,
        "target_height": 0,
    }

    collection_name = os.path.splitext(os.path.basename(out))[0]

    coll = {
        "name": collection_name,
        "version": 2,
        "canvases": [],
        "groups": [],
        "sources": [scene, src],
        "scene_order": [{"name": "SSF 测试场景"}],
        "current_scene": "SSF 测试场景",
        "current_program_scene": "SSF 测试场景",
        "current_transition": "Cut",
        "transition_duration": 300,
        "transitions": [],
        "quick_transitions": [],
        "saved_projectors": [],
        "preview_locked": False,
        "scaling_enabled": False,
        "virtual-camera": {"type2": 0},
        "modules": {},
        "resolution": {"x": 1920, "y": 1080},
    }

    with open(out, "w", encoding="utf-8") as fh:
        json.dump(coll, fh, ensure_ascii=False, indent=2)

    print("已生成:", out)
    print("  process_list     :", processes or "(空)")
    print("  allow_tool_windows:", allow_tool_windows)
    print("  collection       :", collection_name)
    return 0


if __name__ == "__main__":
    sys.exit(main())

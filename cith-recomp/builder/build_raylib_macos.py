#!/usr/bin/env python3
"""Build raylib (GLFW + glad + miniaudio) as libraylib.dylib on a Mac, for the macOS runtime kit.

raylib's macOS backends include Cocoa/IOKit/CoreAudio headers, which only the Apple SDK
provides, so this is the one part of the kit that is compiled on a Mac. It needs nothing but
the Xcode Command Line Tools (xcrun clang) and the system python3 - no CMake.

Input is the folder build_ps2_kit.py --platform macos-* writes (<work>/raylib-macos): raylib's
src/ tree plus raylib_flags.json, the compile definitions of that very configure, so the dylib
has the same raylib feature set as the Linux and Windows kits.

    python3 build_raylib_macos.py --src <work>/raylib-macos --out libraylib.dylib [--arch arm64]

raylib is plain C, so no C++ runtime crosses the dylib boundary. The install name is
@rpath/libraylib.dylib; the game finds it in Contents/Frameworks of its .app.
"""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

# raylib 5.5 translation units for the desktop (GLFW) platform; rglfw.c is GLFW's Cocoa backend.
SOURCES = ("rcore.c", "rshapes.c", "rtextures.c", "rtext.c", "rmodels.c", "utils.c", "raudio.c", "rglfw.c")
FRAMEWORKS = ("Cocoa", "IOKit", "CoreVideo", "CoreFoundation", "OpenGL", "CoreAudio", "AudioToolbox", "AudioUnit")
ARCH_MIN = {"arm64": "13.0", "x86_64": "13.0"}


def _replace_once(text: str, old: str, new: str, label: str) -> str:
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"macOS raylib patch anchor '{label}' matched {count} times (expected 1)")
    return text.replace(old, new, 1)


def patch_raylib_macos_sources(src: Path) -> None:
    """Apply idempotent macOS SoundSource / app-activation fixes to vendored raylib sources."""
    ma_path = src / "external" / "miniaudio.h"
    ma_text = ma_path.read_text(encoding="utf-8")
    if "/* CITH_MACOS_DEFAULT_OUTPUT */" not in ma_text:
        ma_text = _replace_once(
            ma_text,
            "    AURenderCallbackStruct callbackInfo;\n#if defined(MA_APPLE_DESKTOP)\n    AudioObjectID deviceObjectID;\n#endif",
            "    AURenderCallbackStruct callbackInfo;\n#if defined(MA_APPLE_DESKTOP)\n    AudioObjectID deviceObjectID;\n    ma_bool32 useDefaultOutput = MA_FALSE; /* CITH_MACOS_DEFAULT_OUTPUT */\n#endif",
            "miniaudio useDefaultOutput decl",
        )
        ma_text = _replace_once(
            ma_text,
            "    /* Audio unit. */\n"
            "    status = ((ma_AudioComponentInstanceNew_proc)pContext->coreaudio.AudioComponentInstanceNew)((AudioComponent)pContext->coreaudio.component, (AudioUnit*)&pData->audioUnit);\n"
            "    if (status != noErr) {\n"
            "        return ma_result_from_OSStatus(status);\n"
            "    }",
            "    /* Audio unit: prefer DefaultOutput on macOS desktop default playback so SoundSource sees the app cleanly. */\n"
            "#if defined(MA_APPLE_DESKTOP)\n"
            "    if (deviceType == ma_device_type_playback && pDeviceID == NULL) {\n"
            "        AudioComponentDescription defaultDesc;\n"
            "        defaultDesc.componentType         = kAudioUnitType_Output;\n"
            "        defaultDesc.componentSubType      = kAudioUnitSubType_DefaultOutput;\n"
            "        defaultDesc.componentManufacturer = kAudioUnitManufacturer_Apple;\n"
            "        defaultDesc.componentFlags        = 0;\n"
            "        defaultDesc.componentFlagsMask    = 0;\n"
            "        AudioComponent defaultComp = ((ma_AudioComponentFindNext_proc)pContext->coreaudio.AudioComponentFindNext)(NULL, &defaultDesc);\n"
            "        if (defaultComp != NULL) {\n"
            "            status = ((ma_AudioComponentInstanceNew_proc)pContext->coreaudio.AudioComponentInstanceNew)(defaultComp, (AudioUnit*)&pData->audioUnit);\n"
            "            if (status == noErr) {\n"
            "                useDefaultOutput = MA_TRUE;\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "#endif\n"
            "    if (pData->audioUnit == NULL) {\n"
            "        status = ((ma_AudioComponentInstanceNew_proc)pContext->coreaudio.AudioComponentInstanceNew)((AudioComponent)pContext->coreaudio.component, (AudioUnit*)&pData->audioUnit);\n"
            "        if (status != noErr) {\n"
            "            return ma_result_from_OSStatus(status);\n"
            "        }\n"
            "    }",
            "miniaudio AudioComponentInstanceNew",
        )
        ma_text = _replace_once(
            ma_text,
            "    /* The input/output buses need to be explicitly enabled and disabled. We set the flag based on the output unit first, then we just swap it for input. */\n"
            "    enableIOFlag = 1;\n"
            "    if (deviceType == ma_device_type_capture) {\n"
            "        enableIOFlag = 0;\n"
            "    }\n\n"
            "    status = ((ma_AudioUnitSetProperty_proc)pContext->coreaudio.AudioUnitSetProperty)(pData->audioUnit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, MA_COREAUDIO_OUTPUT_BUS, &enableIOFlag, sizeof(enableIOFlag));\n"
            "    if (status != noErr) {\n"
            "        ((ma_AudioComponentInstanceDispose_proc)pContext->coreaudio.AudioComponentInstanceDispose)(pData->audioUnit);\n"
            "        return ma_result_from_OSStatus(status);\n"
            "    }\n\n"
            "    enableIOFlag = (enableIOFlag == 0) ? 1 : 0;\n"
            "    status = ((ma_AudioUnitSetProperty_proc)pContext->coreaudio.AudioUnitSetProperty)(pData->audioUnit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, MA_COREAUDIO_INPUT_BUS, &enableIOFlag, sizeof(enableIOFlag));\n"
            "    if (status != noErr) {\n"
            "        ((ma_AudioComponentInstanceDispose_proc)pContext->coreaudio.AudioComponentInstanceDispose)(pData->audioUnit);\n"
            "        return ma_result_from_OSStatus(status);\n"
            "    }",
            "    /* The input/output buses need to be explicitly enabled and disabled for HALOutput (not DefaultOutput). */\n"
            "#if defined(MA_APPLE_DESKTOP)\n"
            "    if (!useDefaultOutput)\n"
            "#endif\n"
            "    {\n"
            "        enableIOFlag = 1;\n"
            "        if (deviceType == ma_device_type_capture) {\n"
            "            enableIOFlag = 0;\n"
            "        }\n\n"
            "        status = ((ma_AudioUnitSetProperty_proc)pContext->coreaudio.AudioUnitSetProperty)(pData->audioUnit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, MA_COREAUDIO_OUTPUT_BUS, &enableIOFlag, sizeof(enableIOFlag));\n"
            "        if (status != noErr) {\n"
            "            ((ma_AudioComponentInstanceDispose_proc)pContext->coreaudio.AudioComponentInstanceDispose)(pData->audioUnit);\n"
            "            return ma_result_from_OSStatus(status);\n"
            "        }\n\n"
            "        enableIOFlag = (enableIOFlag == 0) ? 1 : 0;\n"
            "        status = ((ma_AudioUnitSetProperty_proc)pContext->coreaudio.AudioUnitSetProperty)(pData->audioUnit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, MA_COREAUDIO_INPUT_BUS, &enableIOFlag, sizeof(enableIOFlag));\n"
            "        if (status != noErr) {\n"
            "            ((ma_AudioComponentInstanceDispose_proc)pContext->coreaudio.AudioComponentInstanceDispose)(pData->audioUnit);\n"
            "            return ma_result_from_OSStatus(status);\n"
            "        }\n"
            "    }",
            "miniaudio EnableIO",
        )
        ma_text = _replace_once(
            ma_text,
            "#if defined(MA_APPLE_DESKTOP)\n"
            "    status = ((ma_AudioUnitSetProperty_proc)pContext->coreaudio.AudioUnitSetProperty)(pData->audioUnit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &deviceObjectID, sizeof(deviceObjectID));\n"
            "    if (status != noErr) {\n"
            "        ((ma_AudioComponentInstanceDispose_proc)pContext->coreaudio.AudioComponentInstanceDispose)(pData->audioUnit);\n"
            "        return ma_result_from_OSStatus(result);\n"
            "    }\n"
            "#else",
            "#if defined(MA_APPLE_DESKTOP)\n"
            "    if (!useDefaultOutput) {\n"
            "        status = ((ma_AudioUnitSetProperty_proc)pContext->coreaudio.AudioUnitSetProperty)(pData->audioUnit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &deviceObjectID, sizeof(deviceObjectID));\n"
            "        if (status != noErr) {\n"
            "            ((ma_AudioComponentInstanceDispose_proc)pContext->coreaudio.AudioComponentInstanceDispose)(pData->audioUnit);\n"
            "            return ma_result_from_OSStatus(status);\n"
            "        }\n"
            "    }\n"
            "#else",
            "miniaudio CurrentDevice",
        )
        ma_path.write_text(ma_text, encoding="utf-8")

    if "/* CITH_MACOS_DEFAULT_OUTPUT_V2 */" not in ma_text:
        v2_buf_block = (
            "#if defined(MA_APPLE_DESKTOP)\n"
            "    if (!useDefaultOutput) {\n"
            "        result = ma_set_AudioObject_buffer_size_in_frames(pContext, deviceObjectID, deviceType, &actualPeriodSizeInFrames);\n"
            "        if (result != MA_SUCCESS) {\n"
            "            return result;\n"
            "        }\n"
            "    } else {\n"
            "        /* CITH_MACOS_DEFAULT_OUTPUT_V2 */\n"
            "        AudioObjectPropertyAddress bufProp;\n"
            "        UInt32 devBufFrames = 0;\n"
            "        UInt32 devBufSize = sizeof(devBufFrames);\n"
            "        bufProp.mSelector = kAudioDevicePropertyBufferFrameSize;\n"
            "        bufProp.mScope    = kAudioObjectPropertyScopeOutput;\n"
            "        bufProp.mElement  = AUDIO_OBJECT_PROPERTY_ELEMENT;\n"
            "        if (((ma_AudioObjectGetPropertyData_proc)pContext->coreaudio.AudioObjectGetPropertyData)(deviceObjectID, &bufProp, 0, NULL, &devBufSize, &devBufFrames) == noErr && devBufFrames > 0) {\n"
            "            actualPeriodSizeInFrames = devBufFrames;\n"
            "        }\n"
            "        result = MA_SUCCESS;\n"
            "    }\n"
            "#else"
        )
        v1_buf_block = (
            "#if defined(MA_APPLE_DESKTOP)\n"
            "    if (!useDefaultOutput) {\n"
            "        result = ma_set_AudioObject_buffer_size_in_frames(pContext, deviceObjectID, deviceType, &actualPeriodSizeInFrames);\n"
            "        if (result != MA_SUCCESS) {\n"
            "            return result;\n"
            "        }\n"
            "    }\n"
            "#else"
        )
        orig_buf_block = (
            "#if defined(MA_APPLE_DESKTOP)\n"
            "    result = ma_set_AudioObject_buffer_size_in_frames(pContext, deviceObjectID, deviceType, &actualPeriodSizeInFrames);\n"
            "    if (result != MA_SUCCESS) {\n"
            "        return result;\n"
            "    }\n"
            "#else"
        )
        if v1_buf_block in ma_text:
            ma_text = _replace_once(ma_text, v1_buf_block, v2_buf_block, "miniaudio buffer_size_in_frames v1->v2")
        else:
            ma_text = _replace_once(ma_text, orig_buf_block, v2_buf_block, "miniaudio buffer_size_in_frames orig->v2")

        ma_text = _replace_once(
            ma_text,
            "    status = ((ma_AudioUnitSetProperty_proc)pContext->coreaudio.AudioUnitSetProperty)(pData->audioUnit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &actualPeriodSizeInFrames, sizeof(actualPeriodSizeInFrames));",
            "#if defined(MA_APPLE_DESKTOP)\n"
            "    {\n"
            "        UInt32 maxFramesPerSlice = (useDefaultOutput && actualPeriodSizeInFrames < 4096) ? 4096 : actualPeriodSizeInFrames;\n"
            "        status = ((ma_AudioUnitSetProperty_proc)pContext->coreaudio.AudioUnitSetProperty)(pData->audioUnit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxFramesPerSlice, sizeof(maxFramesPerSlice));\n"
            "    }\n"
            "#else\n"
            "    status = ((ma_AudioUnitSetProperty_proc)pContext->coreaudio.AudioUnitSetProperty)(pData->audioUnit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &actualPeriodSizeInFrames, sizeof(actualPeriodSizeInFrames));\n"
            "#endif",
            "miniaudio MaximumFramesPerSlice v2",
        )
        ma_path.write_text(ma_text, encoding="utf-8")

    cocoa_path = src / "external" / "glfw" / "src" / "cocoa_init.m"
    cocoa_text = cocoa_path.read_text(encoding="utf-8")
    if "/* CITH_MACOS_ACTIVATION_ORDER */" not in cocoa_text:
        cocoa_text = _replace_once(
            cocoa_text,
            "    if (![[NSRunningApplication currentApplication] isFinishedLaunching])\n"
            "        [NSApp run];\n\n"
            "    // In case we are unbundled, make us a proper UI application\n"
            "    if (_glfw.hints.init.ns.menubar)\n"
            "        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];",
            "    /* CITH_MACOS_ACTIVATION_ORDER */\n"
            "    // Set activation policy before finishLaunching so macOS registers us as a regular UI/audio app.\n"
            "    if (_glfw.hints.init.ns.menubar)\n"
            "        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];\n\n"
            "    if (![[NSRunningApplication currentApplication] isFinishedLaunching])\n"
            "        [NSApp run];",
            "glfw activation policy order",
        )
        cocoa_path.write_text(cocoa_text, encoding="utf-8")


def run(cmd):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], check=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", type=Path, required=True, help="raylib-macos folder from build_ps2_kit.py")
    ap.add_argument("--out", type=Path, required=False, help="Output libraylib.dylib")
    ap.add_argument("--arch", choices=sorted(ARCH_MIN), default="arm64")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--patch-only", action="store_true", help="Apply macOS source patches and exit")
    args = ap.parse_args()

    src = args.src / "src"
    patch_raylib_macos_sources(src)
    if args.patch_only:
        print(f"raylib macOS patches verified: {src}", flush=True)
        return 0
    if not args.out:
        ap.error("the following arguments are required: --out")
    if sys.platform != "darwin":
        ap.error("run this on a Mac (raylib's Cocoa/CoreAudio backends need the Apple SDK)")
    flags = json.loads((args.src / "raylib_flags.json").read_text(encoding="utf-8"))
    sdk = subprocess.run(["xcrun", "--show-sdk-path"], check=True, capture_output=True,
                         text=True).stdout.strip()
    target = ["-arch", args.arch, f"-mmacosx-version-min={ARCH_MIN[args.arch]}", "-isysroot", sdk]
    common = [*target, "-fPIC", "-DMA_NO_RUNTIME_LINKING", *flags["cflags"], *flags["defines"],
              "-I", src, "-isystem", src / "external" / "glfw" / "include"]

    objs_dir = Path(tempfile.mkdtemp(prefix="raylib-macos-"))
    try:
        procs, objs = [], []
        for name in SOURCES:
            obj = objs_dir / (name + ".o")
            lang = ["-x", "objective-c"] if name == "rglfw.c" else []
            cmd = ["xcrun", "clang", *lang, *common, "-c", src / name, "-o", obj]
            print("+", " ".join(str(c) for c in cmd), flush=True)
            procs.append(subprocess.Popen([str(c) for c in cmd]))
            objs.append(obj)
            while len([p for p in procs if p.poll() is None]) >= args.jobs:
                next(p for p in procs if p.poll() is None).wait()
        if any(p.wait() != 0 for p in procs):
            raise SystemExit("raylib compile failed")
        args.out.parent.mkdir(parents=True, exist_ok=True)
        link = ["xcrun", "clang", *target, "-dynamiclib", "-o", args.out.resolve(), *objs,
                "-Wl,-install_name,@rpath/libraylib.dylib", "-Wl,-headerpad_max_install_names"]
        for fw in FRAMEWORKS:
            link += ["-framework", fw]
        run(link)
    finally:
        shutil.rmtree(objs_dir, ignore_errors=True)
    print(f"raylib dylib: {args.out}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

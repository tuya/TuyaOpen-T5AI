#!/usr/bin/env python3
# coding=utf-8
# 参数说明：
# $1 - params path: $1/build_param.[cmake/config/json]
# $2 - user cmd: build/clean/...

import os
import subprocess
import sys
import json

from tools.util import (
    copy_file, need_settarget, record_target,
    calc_md5sum, do_subprocess, get_system_name
)
from tools.download_toolchain import get_toolchain_package_info
from tools.build_manifest import generate_t5_build_manifest


def clean(build_root, toolchain_folder_path, bash_path):
    '''
    make distclean
    make distclean -C ./bk_idk/
    '''
    build_root = build_root.replace("\\", "/")
    toolchain_folder_path = toolchain_folder_path.replace("\\", "/")
    cmd = f"export TUYA_TOOLCHAIN_PATH={toolchain_folder_path}; "
    cmd += f"cd {build_root}; make distclean"
    if os.path.exists(bash_path):  # only for windows
        cmd = f"{bash_path} -c '{cmd}'"
    do_subprocess(cmd)
    pass


def parser_para_file(json_file):
    if not os.path.isfile(json_file):
        print(f"Error: Not found [{json_file}].")
        return {}
    try:
        f = open(json_file, 'r', encoding='utf-8')
        json_data = json.load(f)
        f.close()
    except Exception as e:
        print(f"Parser json error:  [{str(e)}].")
        return {}
    return json_data


def set_environment(root, build_param_path, param_data):
    os.environ["TUYA_PROJECT_DIR"] = root
    os.environ["BUILD_PARAM_DIR"] = build_param_path
    os.environ["TUYA_HEADER_DIR"] = param_data["OPEN_HEADER_DIR"]
    os.environ["TUYA_LIBS_DIR"] = param_data["OPEN_LIBS_DIR"]
    os.environ["TUYA_LIBS"] = param_data["PLATFORM_NEED_LIBS"]
    os.environ["TUYA_APP_NAME"] = param_data["CONFIG_PROJECT_NAME"]
    os.environ["TUYA_APP_VERSION"] = param_data["CONFIG_PROJECT_VERSION"]
    # TuyaOpen: 传递输出目录给 tuya_package.py
    os.environ["TUYA_BIN_OUTPUT_DIR"] = param_data["BIN_OUTPUT_DIR"]
    open_root = param_data["OPEN_ROOT"]
    board_path = os.path.join(open_root, "boards", "T5AI")
    os.environ["TUYAOS_BOARD_PATH"] = board_path
    pass


def _board_log_uart_intent(param_data):
    '''"0"/"1"/... for a board that sets CONFIG_BOARD_LOG_UART_PORT, else "default".'''
    p = param_data.get("CONFIG_BOARD_LOG_UART_PORT")
    return (str(p) if p is not None else "default"), p


def set_board_log_uart_env(build_param_path, param_data):
    '''
    TuyaOpen: let a board move the CP-core log UART. Single-UART boards set
    CONFIG_BOARD_LOG_UART_PORT (e.g. 0) in their Kconfig; write it as a config
    fragment that build.cmake appends last so it overrides the project default
    (CP CONFIG_UART_PRINT_PORT). Boards that do not set it keep the UART1 default.
    '''
    _, port = _board_log_uart_intent(param_data)
    if port is not None:
        frag = os.path.join(build_param_path, "tuya_logport.config")
        with open(frag, "w", encoding="utf-8") as f:
            f.write(f"CONFIG_UART_PRINT_PORT={port}\n")
        os.environ["TUYA_APP_SDKCONFIG_APPEND"] = frag
    else:
        os.environ.pop("TUYA_APP_SDKCONFIG_APPEND", None)


def sync_board_log_uart(build_root, param_data):
    '''
    armino intentionally preserves the generated sdkconfig.h across `make clean`
    (build_main.mk saves/restores it): a fresh env must not compile with a missing
    sdkconfig.h, because lwip pulls it in as a build-env header. confgen also lets an
    existing sdkconfig override the defaults. So when the log-port intent CHANGES
    (board switch), the fragment alone can't win — wipe the generated config so it
    regenerates from the defaults.

    Safety wrt the sdkconfig.h-must-exist rule:
      - We only wipe on an ACTUAL intent change, so same-board / normal-board builds
        never touch the preserved sdkconfig.h.
      - Wiping build/bk7258 leaves the tree equal to a fresh clone (dir absent),
        which `tos build` handles: it re-runs prepare_platform and confgen writes a
        new sdkconfig.h before the compile step. The isdir() guard also skips the
        wipe when the dir does not exist yet.

    Must run AFTER any make-clean (clean cp's sdkconfig.h out of build/bk7258) and
    BEFORE the build, so it is called from do_with_compile, not setup_build.
    '''
    intent, port = _board_log_uart_intent(param_data)
    gen_dir = os.path.join(build_root, "build", "bk7258")
    stamp = os.path.join(build_root, "build", ".tuya_logport_intent")

    prev = None
    if os.path.isfile(stamp):
        with open(stamp, "r", encoding="utf-8") as f:
            prev = f.read().strip()

    # prev is None => fresh build tree (or right after clean): only force a regen
    # for single-UART boards, which need the non-default port baked in.
    need_wipe = (port is not None) if prev is None else (prev != intent)

    if need_wipe and os.path.isdir(gen_dir):
        import shutil
        print(f"[tuya] log-uart intent changed ({prev} -> {intent}), "
              f"wiping generated config: {gen_dir}")
        shutil.rmtree(gen_dir, ignore_errors=True)

    os.makedirs(os.path.dirname(stamp), exist_ok=True)
    with open(stamp, "w", encoding="utf-8") as f:
        f.write(intent)


def check_bootloader_bin(build_root) -> bool:
    boot_file = os.path.join(build_root, "cp",
                             "components", "bk_libs",
                             "bk7258", "bootloader",
                             "normal_bootloader",
                             "bootloader.bin")
    real_md5sum = calc_md5sum(boot_file)
    exp_md5sum = "04071779f81970998f2b7c0a00fe5d76"
    if real_md5sum != exp_md5sum:
        print(f"Error md5sum: real[{real_md5sum}], expectation[{exp_md5sum}]")
        return False

    return True


def setup_build(root, build_root, build_param_path, param_data):
    set_environment(root, build_param_path, param_data)
    set_board_log_uart_env(build_param_path, param_data)

    if not check_bootloader_bin(build_root):
        print("Error: check bootloader bin failed.")
        return False

    return True


def build(build_root, toolchain_folder_path, bash_path,
          target, app_name, app_ver) -> bool:
    build_root = build_root.replace("\\", "/")
    toolchain_folder_path = toolchain_folder_path.replace("\\", "/")
    cmd = f"export TUYA_TOOLCHAIN_PATH={toolchain_folder_path}; "
    cmd += f"cd {build_root}; make {target} PROJECT=tuya_app"
    cmd += f" APP_NAME={app_name}"
    cmd += f" APP_VERSION={app_ver}"
    cmd += " -j"
    if os.path.exists(bash_path):  # only for windows
        cmd = f"{bash_path} -c '{cmd}'"

    ret = do_subprocess(cmd)

    if ret != 0:
        print("Error: Build error.")
        return False
    return True


def create_ua_file(build_root, target, ua_bin_file):
    build_path = os.path.join(build_root, "build", target, "tuya_app")
    cp_bin = os.path.join(build_path, target, "app.bin")
    ap_bin = os.path.join(build_path, f"{target}_ap", "app.bin")

    project_path = os.path.join(build_root, "projects", "tuya_app")
    partition_file = os.path.join(project_path, "partitions",
                                  target, "auto_partitions.csv")
    create_ua_py = os.path.join(project_path, "tuya_scripts",
                                "create_ua_file.py")

    cmd = f"python {create_ua_py} {partition_file} {cp_bin} {ap_bin}  \
--ua_file={ua_bin_file}"

    if 0 != do_subprocess(cmd):
        print("Error: create_ua_file.py failed.")
        return False

    return True


def get_section_offset(build_root, map_file, section_name):
    get_section_offset_py = os.path.join(build_root, "projects", "tuya_app",
                                         "tuya_scripts", "get_map_section.py")

    try:
        result = subprocess.run(
            ["python", get_section_offset_py, map_file, section_name],
            capture_output=True,
            text=True,
            check=True
        )
        return result.stdout.strip()
    except subprocess.CalledProcessError as e:
        print(f"执行脚本失败: {e.stderr}")
        return None
    except FileNotFoundError:
        print(f"错误: 未找到脚本 {get_section_offset_py}")
        return None


def create_ug_file(build_root, target, ua_bin_file, ug_bin_file):
    ap_map_file = os.path.join(build_root, "build", target, "tuya_app",
                               f"{target}_ap", "app.map")

    ap_ty_section_addr = get_section_offset(build_root, ap_map_file,
                                            "_ty_section_start")
    ap_start_section_addr = get_section_offset(build_root, ap_map_file,
                                               "__vector_core0_table")

    # 1MB (1048576)
    split_point = int(ap_ty_section_addr, 10) \
        - int(ap_start_section_addr, 10) \
        + 1048576

    print(f"ap_start_section_addr: {ap_start_section_addr}")
    print(f"ap_ty_section_addr: {ap_ty_section_addr}")
    print(f"split_point: {split_point}")

    scripts_path = os.path.join(build_root, "projects", "tuya_app",
                                "tuya_scripts")
    ota_bin_tool = os.path.join(scripts_path, "diff2ya")
    format_bin_py = os.path.join(scripts_path, "format_up_bin.py")

    bin_path = os.path.dirname(ug_bin_file)
    tmp_bin_file = os.path.join(bin_path, "tmp_ug_file.bin")

    cmd = f"python {format_bin_py} {ua_bin_file} {tmp_bin_file} \
6b8000 1000 0 1000 10D0 {split_point} -v"

    if 0 != do_subprocess(cmd):
        print("Error: format bin failed.")
        return False

    cmd = f"{ota_bin_tool} {tmp_bin_file} {tmp_bin_file} {ug_bin_file} 0"
    if 0 != do_subprocess(cmd):
        print("Error: ota bin failed.")
        return False

    return True


def copy_assets(build_root, target, param_data):
    build_path = os.path.join(build_root, "build", target,
                              "tuya_app", "package")
    app_all_bin = os.path.join(build_path, "all-app.bin")
    if not os.path.exists(app_all_bin):
        print(f"Error: Not found {app_all_bin}.")
        return False

    ua_file_bin = os.path.join(build_path, "ua_file.bin")
    ug_file_bin = os.path.join(build_path, "ug_file.bin")

    create_ua_file(build_root, target, ua_file_bin)
    create_ug_file(build_root, target, ua_file_bin, ug_file_bin)

    app_name = param_data["CONFIG_PROJECT_NAME"]
    app_ver = param_data["CONFIG_PROJECT_VERSION"]
    output_path = param_data["BIN_OUTPUT_DIR"]
    debug_path = os.path.join(output_path, "debug")
    os.makedirs(output_path, exist_ok=True)
    os.makedirs(debug_path, exist_ok=True)
    try:
        copy_file(app_all_bin,
                  os.path.join(output_path, f"{app_name}_QIO_{app_ver}.bin"))
        copy_file(ua_file_bin,
                  os.path.join(output_path, f"{app_name}_UA_{app_ver}.bin"))
        copy_file(ug_file_bin,
                  os.path.join(output_path, f"{app_name}_UG_{app_ver}.bin"))
    except Exception as e:
        print(f"Error: copy assets: {str(e)}")
        return False

    return True


def do_with_compile(root, build_root, user_cmd,
                    target, build_param_path, param_data,
                    toolchain_folder_path, bash_path):
    # Setup build
    if not setup_build(root, build_root, build_param_path, param_data):
        sys.exit(1)

    # clean project
    app_target_file = os.path.join(build_root, ".app")
    app_name = param_data["CONFIG_PROJECT_NAME"]
    if "clean" == user_cmd or need_settarget(app_target_file, app_name):
        clean(build_root, toolchain_folder_path, bash_path)
        if "clean" == user_cmd:
            sys.exit(0)

    # Force a config regen if the board's log-UART intent changed (after any clean,
    # before the build). See sync_board_log_uart() for why this is necessary.
    sync_board_log_uart(build_root, param_data)

    # build project
    record_target(app_target_file, app_name)
    app_ver = param_data["CONFIG_PROJECT_VERSION"]
    if not build(build_root, toolchain_folder_path, bash_path,
                 target, app_name, app_ver):
        sys.exit(1)
    pass


def main():
    '''
    1. 提前配置一些环境变量
    1. 如果编译的项目变化，则清理现场
    1. 拷贝产物到输出路径中
    '''
    if len(sys.argv) < 2:
        print(f"Error: At least 2 parameters are needed {sys.argv}.")
    build_param_path = sys.argv[1]
    user_cmd = sys.argv[2]
    target = "bk7258"

    # setup environment
    root = os.path.dirname(os.path.abspath(__file__))
    build_root = os.path.join(root, "t5_os")
    build_param_file = os.path.join(build_param_path, "build_param.json")
    param_data = parser_para_file(build_param_file)
    if not len(param_data):
        sys.exit(1)

    # toolchain folder path
    platform_root = os.path.abspath(os.path.join(root, ".."))
    toolchain_root = os.path.join(platform_root, "tools")
    toolchain_package_info = get_toolchain_package_info()
    toolchain_folder = toolchain_package_info["folder"]
    toolchain_folder_path = os.path.join(toolchain_root, toolchain_folder)

    # bash path
    bash_path = ""
    if "windows" == get_system_name():
        bash_path = os.path.join(root, "tools", "bash", "bin", "bash.exe")

    do_with_compile(root, build_root, user_cmd, target,
                    build_param_path, param_data,
                    toolchain_folder_path, bash_path)

    # Generate standardized artifacts/ and artifacts/build-manifest.json at the
    # platform adapter layer (non-fatal, keeps upstream t5_os/ untouched).
    try:
        tuya_app_build = os.path.join(build_root, "build", target, "tuya_app")
        partitions_dir = os.path.join(build_root, "projects", "tuya_app", "partitions", target)
        manifest_path = generate_t5_build_manifest(
            output_path=param_data["BIN_OUTPUT_DIR"],
            app_name=param_data["CONFIG_PROJECT_NAME"],
            version=param_data["CONFIG_PROJECT_VERSION"],
            chip=target,
            partition_csv=os.path.join(partitions_dir, "auto_partitions.csv"),
            ram_regions_csv=os.path.join(partitions_dir, "ram_regions.csv"),
            cp_build_dir=os.path.join(tuya_app_build, target),
            ap_build_dir=os.path.join(tuya_app_build, f"{target}_ap"),
            platform_name=param_data.get("CONFIG_PLATFORM_CHOICE") or "T5AI",
            product_line="tuyaopen",
            board=param_data.get("CONFIG_BOARD_CHOICE") or param_data.get("PLATFORM_BOARD") or None,
            framework=param_data.get("CONFIG_FRAMEWORK_CHOICE") or None,
            sdk_root=param_data.get("OPEN_ROOT") or None,
            platform_root=root,
        )
        print(f"[T5AI] build-manifest: {manifest_path}")
    except Exception as exc:
        print(f"Warning: failed to generate artifacts/build-manifest.json (non-fatal): {exc}")

    # TuyaOpen: 打包和复制已由 tuya_package.py 在 make package 阶段完成，此处跳过
    # if not copy_assets(build_root, target, param_data):
    #     sys.exit(1)

    sys.exit(0)


if __name__ == "__main__":
    main()

# kbsp's part in the project: where `idf.py flash` writes an app.
#
# ESP-IDF's `flash` target writes a bootloader, the partition table, a blank
# otadata and the app at the first app partition, and on the Kode Dot that
# partition is kodeOS's factory slot: flashing an app that way puts the app
# where kodeOS was, and the board then starts the app with nothing to start it
# from. An app goes in through the mailbox instead (app_pending): kodeOS adopts
# it at the next boot, installs it in the apps region and runs it.
#
# So in the app role, kbsp_flash_to_mailbox() runs once the project's
# CMakeLists has been read, and leaves `flash` and `app-flash` one image each:
# the app, at app_pending's offset in the board's partition table. Everything
# that reads those targets follows - `idf.py flash`, the VS Code extension's
# Flash button and its debug launch, which read build/flasher_args.json. kodeOS
# itself is the OS role and keeps ESP-IDF's targets as they are.
# `idf.py erase-flash` is not a flash target and still erases the whole chip.
#
# The same role moves ESP-IDF's size check. ESP-IDF checks an image against the
# smallest app partition, and here those are kodeOS's three 4 MB slots, where an
# app never goes: an app lives in the apps region, so that is the partition it
# is checked against. And `flash` refuses an image the mailbox cannot hold,
# which an install over the console still can.
#
# An app's files travel with it. A folder named data beside the project's
# CMakeLists.txt, in any case, holding a file that is not hidden, makes
# kbsp_pack_app_files() run the packer (tools/mkkfw.py here, with IDF's
# Python) over the image and that folder: build/<project>.kfw is the app and
# its files in one package, and `flash` and `app-flash` write it to the
# mailbox in place of the image; kodeOS writes the files into the app's
# folder where the choice of CONFIG_KBSP_APP_FILES_DEST_AUTO,
# CONFIG_KBSP_APP_FILES_DEST_SD and CONFIG_KBSP_APP_FILES_DEST_FLASH says
# (the card when it takes them, the card alone, the internal memory alone).
# With no such folder, or with CONFIG_KBSP_APP_FILES_DEST_NONE, the image
# goes alone. Which files there are is the packer's to say (`--list`, the
# same rules it packs by), read at configure time; two globs make the build
# configure again when the folder or a file in it appears or goes, and every
# file is a dependency of the package, so a changed file packs it again and
# a stale package is never flashed. A refusal by the packer stops the
# configure or the build with its one line.

# The partition an app is flashed to, by its name in partitions.csv.
set(KBSP_MAILBOX_PARTITION "app_pending")
# The apps region's subtype in partitions.csv (KAPPS_PART_SUBTYPE in kapps_fmt.h).
set(KBSP_APPS_SUBTYPE "0x40")
# The most an image in the mailbox can hold: where the intent sector starts
# (KAPPS_PENDING_INTENT_OFF in kapps_fmt.h).
set(KBSP_MAILBOX_IMAGE_MAX "0x5FF000")

# kode-app-template's first configure runs a throwaway pass (KBSP_FETCH_PASS)
# whose only job is to make the component manager fetch the SDK. It has no
# board settings yet, so its partition table is ESP-IDF's default, with no apps
# region: checking it would stop that pass with a CMake Error the reader sees
# in red on a build that then succeeds. The real configure that follows checks.
if(CONFIG_KODEOS_BOOT_ROLE_APP AND NOT KBSP_FETCH_PASS)
    # ESP-IDF's partition_table component defines the command this replaces; a
    # definition made before it would be the one replaced.
    if(NOT COMMAND partition_table_add_check_size_target)
        message(FATAL_ERROR
            "kbsp: partition_table's project_include.cmake has not run yet, so "
            "the app's size check cannot be moved to the apps region")
    endif()

    # ESP-IDF's partition_table_add_check_size_target(), with an app partition
    # replaced by the apps region. ESP-IDF calls it once, for app_check_size.
    function(partition_table_add_check_size_target target_name)
        cmake_parse_arguments(CMD "" "BINARY_PATH;PARTITION_TYPE;PARTITION_SUBTYPE" "DEPENDS" ${ARGN})
        if(NOT CMD_PARTITION_TYPE STREQUAL "app" OR CMD_PARTITION_SUBTYPE)
            message(FATAL_ERROR
                "kbsp: a size check against ${CMD_PARTITION_TYPE} ${CMD_PARTITION_SUBTYPE} "
                "is not one kbsp knows how to move")
        endif()

        partition_table_get_partition_info(apps
            "--partition-type data --partition-subtype ${KBSP_APPS_SUBTYPE}" "offset")
        if(NOT apps)
            message(FATAL_ERROR
                "kbsp: the partition table has no apps region (data, ${KBSP_APPS_SUBTYPE}), "
                "so this app has nowhere to be installed")
        endif()

        idf_build_get_property(python PYTHON)
        idf_build_get_property(table_bin PARTITION_TABLE_BIN_PATH)
        add_custom_target(${target_name}
            COMMAND ${python} ${PARTITION_TABLE_CHECK_SIZES_TOOL_PATH}
                --offset ${PARTITION_TABLE_OFFSET}
                partition --type data --subtype ${KBSP_APPS_SUBTYPE}
                ${table_bin} ${CMD_BINARY_PATH}
            DEPENDS ${CMD_DEPENDS} partition_table_bin)
    endfunction()
endif()

# Sets out_var to the file `flash` writes: the package of app_bin and the
# project's data folder when that folder has a file to send, app_bin as it is
# otherwise. Both names are relative to the build directory.
function(kbsp_pack_app_files app_bin out_var)
    set(${out_var} "${app_bin}" PARENT_SCOPE)
    idf_build_get_property(build_dir BUILD_DIR)
    idf_build_get_property(project PROJECT_NAME)
    set(package "${project}.kfw")
    if(CONFIG_KBSP_APP_FILES_DEST_NONE)
        # A package left from before the choice is not what `flash` sends.
        file(REMOVE "${build_dir}/${package}")
        return()
    endif()
    # Two globs for their CONFIGURE_DEPENDS alone: every build compares what
    # they match now with what they matched, and configures again on a change.
    file(GLOB folder CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/[Dd][Aa][Tt][Aa]")
    file(GLOB_RECURSE inside CONFIGURE_DEPENDS LIST_DIRECTORIES true
        "${CMAKE_SOURCE_DIR}/[Dd][Aa][Tt][Aa]/*")

    idf_build_get_property(python PYTHON)
    set(packer "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/tools/mkkfw.py")
    set(data "${CMAKE_SOURCE_DIR}/data")
    execute_process(
        COMMAND ${python} -B ${packer} --target app --files ${data} --list
        OUTPUT_VARIABLE listed
        ERROR_VARIABLE why
        RESULT_VARIABLE rc
        ENCODING UTF-8)
    if(NOT rc EQUAL 0)
        string(STRIP "${why}" why)
        message(FATAL_ERROR "kbsp: ${why}")
    endif()
    string(REPLACE "\n" ";" files "${listed}")
    list(REMOVE_ITEM files "")
    if(NOT files)
        # A package left from when the folder had files is no longer the app.
        file(REMOVE "${build_dir}/${package}")
        return()
    endif()

    # The packer's word for the choice: CONFIG_KBSP_APP_FILES_DEST_SD,
    # CONFIG_KBSP_APP_FILES_DEST_FLASH, else CONFIG_KBSP_APP_FILES_DEST_AUTO.
    set(dest auto)
    if(CONFIG_KBSP_APP_FILES_DEST_SD)
        set(dest sd)
    elseif(CONFIG_KBSP_APP_FILES_DEST_FLASH)
        set(dest flash)
    endif()

    # The packer's ceiling refuses a package the mailbox cannot hold as it is
    # packed; kbsp_mailbox_check_size checks what `flash` writes, which is
    # also the bare image the packer never sees when the folder has no files.
    math(EXPR ceiling "${KBSP_MAILBOX_IMAGE_MAX}")
    # ESP-IDF's rule that writes the image names its stamp as the output, not
    # the image, and rewrites the stamp with the image: the stamp is what the
    # package depends on, as ESP-IDF's own signing step does. An image a step
    # of the project's own signs in place leaves the stamp as it was, so that
    # signing alone does not pack the package again.
    add_custom_command(OUTPUT "${build_dir}/${package}"
        COMMAND ${python} -B ${packer} --target app --files ${data}
            --dest ${dest} --ceiling ${ceiling}
            "${build_dir}/${app_bin}" "${build_dir}/${package}"
        DEPENDS "${build_dir}/.bin_timestamp" ${files} ${packer}
            "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/tools/kappdata.py"
        COMMENT "kbsp: packing ${app_bin} and the data folder into ${package}"
        VERBATIM)
    add_custom_target(kbsp_app_package ALL DEPENDS "${build_dir}/${package}")
    add_dependencies(kbsp_app_package gen_project_binary)
    set(${out_var} "${package}" PARENT_SCOPE)
endfunction()

function(kbsp_flash_to_mailbox)
    # Not in the template's fetch pass either: its default table has no mailbox.
    if(NOT CONFIG_KODEOS_BOOT_ROLE_APP OR KBSP_FETCH_PASS)
        return()
    endif()

    idf_build_get_property(app_bin PROJECT_BIN)
    partition_table_get_partition_info(mailbox
        "--partition-name ${KBSP_MAILBOX_PARTITION}" "offset")
    if(NOT mailbox)
        message(FATAL_ERROR
            "kbsp: the partition table has no ${KBSP_MAILBOX_PARTITION} partition, "
            "so this app has nowhere to be flashed")
    endif()

    kbsp_pack_app_files(${app_bin} flashed)
    idf_build_get_property(build_dir BUILD_DIR)
    add_custom_target(kbsp_mailbox_check_size
        COMMAND ${CMAKE_COMMAND}
            -DKBSP_BIN=${build_dir}/${flashed}
            -DKBSP_MAX=${KBSP_MAILBOX_IMAGE_MAX}
            -P ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/check_mailbox_size.cmake
        DEPENDS gen_project_binary)
    if(TARGET kbsp_app_package)
        add_dependencies(kbsp_mailbox_check_size kbsp_app_package)
    endif()

    foreach(target flash app-flash)
        if(TARGET ${target})
            add_dependencies(${target} kbsp_mailbox_check_size)
            set_property(TARGET ${target} PROPERTY IMAGES "${mailbox} ${flashed}")
            set_property(TARGET ${target} PROPERTY FLASH_FILE
                "\"${mailbox}\" : \"${flashed}\"")
            set_property(TARGET ${target} PROPERTY FLASH_ENTRY
                "\"app\" : { \"offset\" : \"${mailbox}\", \"file\" : \"${flashed}\", \"encrypted\" : \"false\" }")
        endif()
    endforeach()
    if(flashed STREQUAL app_bin)
        message(STATUS "kbsp: idf.py flash writes this app to the mailbox at "
                       "${mailbox}; kodeOS installs it at the next boot")
    else()
        message(STATUS "kbsp: idf.py flash writes this app and its data folder "
                       "to the mailbox at ${mailbox} as ${flashed}; kodeOS "
                       "installs both at the next boot")
    endif()
endfunction()

cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL kbsp_flash_to_mailbox)

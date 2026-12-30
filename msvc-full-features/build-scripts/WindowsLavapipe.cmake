#[=======================================================================[

Windows Lavapipe runtime setup
------------------------------

Downloads and stages the Mesa Lavapipe runtime used by SDL_GPU software mode
on Windows. This is a runtime fallback dependency, not a linked build library.

#]=======================================================================]

option(CATA_WINDOWS_LAVAPIPE
    "Download and stage the Windows Mesa Lavapipe runtime for SDL_GPU software mode."
    ON)
set(CATA_WINDOWS_LAVAPIPE_RELEASE "26.1.1" CACHE STRING
    "mesa-dist-win release to use for Lavapipe. Use a release tag such as 26.1.1, or 'latest'.")

function(cata_download_file url output)
    file(DOWNLOAD
        "${url}"
        "${output}"
        SHOW_PROGRESS
        STATUS DOWNLOAD_STATUS
        TLS_VERIFY ON
        ${ARGN}
    )
    list(GET DOWNLOAD_STATUS 0 STATUS_CODE)
    if(NOT STATUS_CODE EQUAL 0)
        list(GET DOWNLOAD_STATUS 1 ERROR_MESSAGE)
        message(FATAL_ERROR "Failed to download ${url}: ${ERROR_MESSAGE}")
    endif()
endfunction()

function(cata_find_latest_mesa_dist_win_asset out_name out_url)
    set(RELEASE_JSON_PATH "${cache_dir}/mesa-dist-win-latest.json")
    cata_download_file(
        "https://api.github.com/repos/pal1000/mesa-dist-win/releases/latest"
        "${RELEASE_JSON_PATH}")
    file(READ "${RELEASE_JSON_PATH}" RELEASE_JSON)
    string(JSON ASSET_COUNT LENGTH "${RELEASE_JSON}" assets)
    if(ASSET_COUNT LESS 1)
        message(FATAL_ERROR "mesa-dist-win latest release has no downloadable assets")
    endif()

    math(EXPR LAST_ASSET_INDEX "${ASSET_COUNT} - 1")
    foreach(ASSET_INDEX RANGE ${LAST_ASSET_INDEX})
        string(JSON ASSET_NAME GET "${RELEASE_JSON}" assets ${ASSET_INDEX} name)
        if(ASSET_NAME MATCHES "^mesa3d-.+-release-msvc\\.7z$")
            string(JSON ASSET_URL GET "${RELEASE_JSON}" assets ${ASSET_INDEX} browser_download_url)
            set(${out_name} "${ASSET_NAME}" PARENT_SCOPE)
            set(${out_url} "${ASSET_URL}" PARENT_SCOPE)
            return()
        endif()
    endforeach()

    message(FATAL_ERROR "Could not find mesa-dist-win release-msvc asset")
endfunction()


function(cata_stage_lavapipe arch)
    if(arch STREQUAL "x64")
        set(manifest lvp_icd.x86_64.json)
    elseif(arch STREQUAL "x86")
        set(manifest lvp_icd.x86.json)
    else()
        message(FATAL_ERROR "Unsupported Mesa architecture: ${arch}")
    endif()

    get_filename_component(cache_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../build-data" ABSOLUTE)
    file(MAKE_DIRECTORY "${cache_dir}")
    file(LOCK "${cache_dir}/mesa-stage.lock" GUARD FUNCTION TIMEOUT 300)
    set(runtime "${cache_dir}/mesa/${arch}")
    set(stamp "${cache_dir}/mesa-${arch}-release.txt")
    if(CATA_WINDOWS_LAVAPIPE_RELEASE STREQUAL "latest")
        cata_find_latest_mesa_dist_win_asset(asset url)
    else()
        set(asset "mesa3d-${CATA_WINDOWS_LAVAPIPE_RELEASE}-release-msvc.7z")
        set(url "https://github.com/pal1000/mesa-dist-win/releases/download/${CATA_WINDOWS_LAVAPIPE_RELEASE}/${asset}")
    endif()

    set(CATA_WINDOWS_LAVAPIPE_RUNTIME_DIR "${runtime}" PARENT_SCOPE)
    if(EXISTS "${stamp}" AND EXISTS "${runtime}/${manifest}" AND EXISTS "${runtime}/vulkan_lvp.dll")
        file(READ "${stamp}" installed)
        if(installed STREQUAL asset)
            return()
        endif()
    endif()

    set(archive "${cache_dir}/${asset}")
    set(hash_args)
    if(asset STREQUAL "mesa3d-26.1.1-release-msvc.7z")
        set(digest d5e90e9ae4d620313b61fbbf8e9a55761454e38b6501c39be6d93449c88780e1)
        set(hash_args EXPECTED_HASH "SHA256=${digest}")
        if(EXISTS "${archive}")
            file(SHA256 "${archive}" actual)
            if(NOT actual STREQUAL digest)
                file(REMOVE "${archive}")
            endif()
        endif()
    endif()
    if(NOT EXISTS "${archive}")
        cata_download_file("${url}" "${archive}.part" ${hash_args})
        file(RENAME "${archive}.part" "${archive}")
    endif()

    set(stage "${cache_dir}/mesa-extract")
    file(MAKE_DIRECTORY "${stage}" "${runtime}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E tar xf "${archive}"
        "${arch}/vulkan_lvp.dll" "${arch}/${manifest}"
        WORKING_DIRECTORY "${stage}" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not extract ${arch} Lavapipe runtime from ${archive}")
    endif()
    foreach(name vulkan_lvp.dll ${manifest})
        file(RENAME "${stage}/${arch}/${name}" "${runtime}/${name}")
    endforeach()
    file(WRITE "${stamp}" "${asset}")
endfunction()

function(cata_setup_windows_lavapipe_runtime)
    if(NOT WIN32 OR NOT CATA_WINDOWS_LAVAPIPE)
        return()
    endif()
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(arch x64)
    else()
        set(arch x86)
    endif()
    cata_stage_lavapipe("${arch}")
    set(CATA_WINDOWS_LAVAPIPE_RUNTIME_DIR "${CATA_WINDOWS_LAVAPIPE_RUNTIME_DIR}" PARENT_SCOPE)
    set(CATA_WINDOWS_LAVAPIPE_ARCH "${arch}" PARENT_SCOPE)
    add_custom_target(cata_windows_lavapipe_runtime)
endfunction()

function(cata_copy_windows_lavapipe_runtime target_name)
    if(TARGET cata_windows_lavapipe_runtime)
        add_custom_command(TARGET ${target_name} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CATA_WINDOWS_LAVAPIPE_RUNTIME_DIR}"
                "$<TARGET_FILE_DIR:${target_name}>/mesa/${CATA_WINDOWS_LAVAPIPE_ARCH}"
            VERBATIM)
    endif()
endfunction()

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    cata_stage_lavapipe("${CATA_WINDOWS_LAVAPIPE_ARCH}")
endif()

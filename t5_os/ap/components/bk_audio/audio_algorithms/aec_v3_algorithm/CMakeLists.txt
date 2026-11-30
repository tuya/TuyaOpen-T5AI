set(incs .)

set(srcs)

if (CONFIG_ADK_AEC_V3_ALGORITHM)

list(APPEND srcs
		aec_v3_algorithm.c
	)


endif()

armino_component_register(SRCS "${srcs}" INCLUDE_DIRS "${incs}" PRIV_REQUIRES bk_common)

if (DEFINED ENV{BUILD_PARAM_DIR} AND NOT "$ENV{BUILD_PARAM_DIR}" STREQUAL "")
    function(tuyaopen_configure_aec_subsys)
        set(CONFIG_AUDIO_MIC_INPUT_DUAL_DMIC OFF)
        include("$ENV{BUILD_PARAM_DIR}/build_param.cmake")
        if (CONFIG_AUDIO_MIC_INPUT_DUAL_DMIC)
            target_compile_definitions(${COMPONENT_LIB} PRIVATE AUDIO_MIC_INPUT_DUAL_DMIC=1)
        endif()
    endfunction()
    tuyaopen_configure_aec_subsys()
endif()

if (CONFIG_ADK_AEC_V3_ALGORITHM)
armino_build_get_property(armino_soc ARMINO_SOC)
set(ap_libs_path $ENV{ARMINO_PATH}/components/bk_libs/${armino_soc}/libs)

get_filename_component(lib_name ${ap_libs_path}/libaec_v3.a NAME)
add_prebuilt_library(${lib_name} "${ap_libs_path}/libaec_v3.a")
target_link_libraries(${COMPONENT_LIB} INTERFACE ${lib_name})
endif()

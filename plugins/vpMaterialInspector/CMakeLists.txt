cmake_minimum_required( VERSION 3.20 FATAL_ERROR )

include( "${SRCDIR}/sdk/JackPluginSDK.cmake" )

set( MATINSP_SOURCE_FILES )
BEGIN_SRC( MATINSP_SOURCE_FILES "Source Files" )
	SRC_GRP(
		SOURCES
		#{
			"MaterialInspectorPlugin.cpp"
		#}
	)
END_SRC( MATINSP_SOURCE_FILES "Source Files" )

add_library(
	matinspector MODULE
	${MATINSP_SOURCE_FILES}
)

set_target_properties(
	matinspector PROPERTIES
	PREFIX ""
	OUTPUT_NAME "vpMaterialInspector"
)

target_compile_definitions( matinspector PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS )
target_include_directories( matinspector PRIVATE "." )
target_use_jackpluginsdk( matinspector "${SRCDIR}/sdk" )

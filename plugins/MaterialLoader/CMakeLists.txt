#-----------------------------------------------------------------------------
#	MaterialLoader
#
#	BlackJack / J.A.C.K. external .mat PBR material loader plugin
#-----------------------------------------------------------------------------

cmake_minimum_required( VERSION 3.20 FATAL_ERROR )

include( "${SRCDIR}/sdk/JackPluginSDK.cmake" )

set( MATLOADER_SOURCE_FILES )
BEGIN_SRC( MATLOADER_SOURCE_FILES "Source Files" )
	SRC_GRP(
		SOURCES
		#{
			"MaterialLoaderPlugin.cpp"
		#}
	)
END_SRC( MATLOADER_SOURCE_FILES "Source Files" )

add_library(
	materialloader MODULE
	${MATLOADER_SOURCE_FILES}
)

set_target_properties(
	materialloader PROPERTIES
	PREFIX ""
	OUTPUT_NAME "MaterialLoader"
)

target_compile_definitions( materialloader PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS )

target_include_directories(
	materialloader PRIVATE
	"."
)

target_use_jackpluginsdk( materialloader "${SRCDIR}/sdk" )

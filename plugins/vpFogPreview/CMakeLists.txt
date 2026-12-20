#-----------------------------------------------------------------------------
#	vpFogPreview
#
#	Live Fog & Skybox Atmosphere Previewer plugin for BlackJack
#-----------------------------------------------------------------------------

cmake_minimum_required( VERSION 3.20 FATAL_ERROR )

include( "${SRCDIR}/sdk/JackPluginSDK.cmake" )

set( FOGPREVIEW_SOURCE_FILES )
BEGIN_SRC( FOGPREVIEW_SOURCE_FILES "Source Files" )
	SRC_GRP(
		SOURCES
		#{
			"FogPreviewPlugin.cpp"
		#}
	)
END_SRC( FOGPREVIEW_SOURCE_FILES "Source Files" )

add_library(
	fogpreview MODULE
	${FOGPREVIEW_SOURCE_FILES}
)

set_target_properties(
	fogpreview PROPERTIES
	PREFIX ""
	OUTPUT_NAME "vpFogPreview"
)

target_compile_definitions( fogpreview PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS )

target_include_directories(
	fogpreview PRIVATE
	"."
)

target_use_jackpluginsdk( fogpreview "${SRCDIR}/sdk" )

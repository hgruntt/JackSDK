#-----------------------------------------------------------------------------
#	vpSoundPreview
#
#	Soundscape / ambient_generic 3D Audio Preview plugin for BlackJack
#-----------------------------------------------------------------------------

cmake_minimum_required( VERSION 3.20 FATAL_ERROR )

include( "${SRCDIR}/sdk/JackPluginSDK.cmake" )

set( SOUNDPREVIEW_SOURCE_FILES )
BEGIN_SRC( SOUNDPREVIEW_SOURCE_FILES "Source Files" )
	SRC_GRP(
		SOURCES
		#{
			"SoundPreviewPlugin.cpp"
		#}
	)
END_SRC( SOUNDPREVIEW_SOURCE_FILES "Source Files" )

add_library(
	soundpreview MODULE
	${SOUNDPREVIEW_SOURCE_FILES}
)

set_target_properties(
	soundpreview PROPERTIES
	PREFIX ""
	OUTPUT_NAME "vpSoundPreview"
)

target_compile_definitions( soundpreview PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS )

target_include_directories(
	soundpreview PRIVATE
	"."
)

target_link_libraries( soundpreview PRIVATE winmm )

target_use_jackpluginsdk( soundpreview "${SRCDIR}/sdk" )

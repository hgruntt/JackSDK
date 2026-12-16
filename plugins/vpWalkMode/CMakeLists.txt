#-----------------------------------------------------------------------------
#	vpWalkMode
#
#	Simple brush-collision Walk Mode plugin for BlackJack
#-----------------------------------------------------------------------------

cmake_minimum_required( VERSION 3.20 FATAL_ERROR )

include( "${SRCDIR}/sdk/JackPluginSDK.cmake" )

set( WALKMODE_SOURCE_FILES )
BEGIN_SRC( WALKMODE_SOURCE_FILES "Source Files" )
	SRC_GRP(
		SOURCES
		#{
			"WalkModePlugin.cpp"
		#}
	)
END_SRC( WALKMODE_SOURCE_FILES "Source Files" )

add_library(
	walkmode MODULE
	${WALKMODE_SOURCE_FILES}
)

set_target_properties(
	walkmode PROPERTIES
	PREFIX ""
	OUTPUT_NAME "vpWalkMode"
)

target_compile_definitions( walkmode PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS )

target_include_directories(
	walkmode PRIVATE
	"."
)

target_use_jackpluginsdk( walkmode "${SRCDIR}/sdk" )

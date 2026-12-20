#-----------------------------------------------------------------------------
#	vpPropScatter
#
#	Prop Scatter & Floor/Surface Aligner plugin for BlackJack
#-----------------------------------------------------------------------------

cmake_minimum_required( VERSION 3.20 FATAL_ERROR )

include( "${SRCDIR}/sdk/JackPluginSDK.cmake" )

set( PROPSCATTER_SOURCE_FILES )
BEGIN_SRC( PROPSCATTER_SOURCE_FILES "Source Files" )
	SRC_GRP(
		SOURCES
		#{
			"PropScatterPlugin.cpp"
		#}
	)
END_SRC( PROPSCATTER_SOURCE_FILES "Source Files" )

add_library(
	propscatter MODULE
	${PROPSCATTER_SOURCE_FILES}
)

set_target_properties(
	propscatter PROPERTIES
	PREFIX ""
	OUTPUT_NAME "vpPropScatter"
)

target_compile_definitions( propscatter PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS )

target_include_directories(
	propscatter PRIVATE
	"."
)

target_link_libraries( propscatter PRIVATE opengl32 )
target_use_jackpluginsdk( propscatter "${SRCDIR}/sdk" )

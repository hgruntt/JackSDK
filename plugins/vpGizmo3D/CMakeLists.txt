#-----------------------------------------------------------------------------
#	vpGizmo3D
#
#	Blender-style 3D Transform Gizmo (Translate / Rotate / Scale) for BlackJack
#-----------------------------------------------------------------------------

cmake_minimum_required( VERSION 3.20 FATAL_ERROR )

include( "${SRCDIR}/sdk/JackPluginSDK.cmake" )

set( GIZMO3D_SOURCE_FILES )
BEGIN_SRC( GIZMO3D_SOURCE_FILES "Source Files" )
	SRC_GRP(
		SOURCES
		#{
			"Gizmo3DPlugin.cpp"
		#}
	)
END_SRC( GIZMO3D_SOURCE_FILES "Source Files" )

add_library(
	gizmo3d MODULE
	${GIZMO3D_SOURCE_FILES}
)

set_target_properties(
	gizmo3d PROPERTIES
	PREFIX ""
	OUTPUT_NAME "vpGizmo3D"
)

target_compile_definitions( gizmo3d PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS )

target_include_directories(
	gizmo3d PRIVATE
	"."
)

target_use_jackpluginsdk( gizmo3d "${SRCDIR}/sdk" )
target_link_libraries( gizmo3d PRIVATE opengl32 )

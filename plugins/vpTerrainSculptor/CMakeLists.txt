cmake_minimum_required( VERSION 3.20 FATAL_ERROR )

include( "${SRCDIR}/sdk/JackPluginSDK.cmake" )

set( TERRAIN_SOURCE_FILES )
BEGIN_SRC( TERRAIN_SOURCE_FILES "Source Files" )
	SRC_GRP(
		SOURCES
		#{
			"TerrainSculptorPlugin.cpp"
		#}
	)
END_SRC( TERRAIN_SOURCE_FILES "Source Files" )

add_library(
	terrainsculptor MODULE
	${TERRAIN_SOURCE_FILES}
)

set_target_properties(
	terrainsculptor PROPERTIES
	PREFIX ""
	OUTPUT_NAME "vpTerrainSculptor"
)

target_compile_definitions( terrainsculptor PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS )
target_include_directories( terrainsculptor PRIVATE "." )
target_use_jackpluginsdk( terrainsculptor "${SRCDIR}/sdk" )
target_link_libraries( terrainsculptor PRIVATE opengl32 )

cmake_minimum_required( VERSION 3.20 FATAL_ERROR )

include( "${SRCDIR}/sdk/JackPluginSDK.cmake" )

set( GRIDFIX_SOURCE_FILES )
BEGIN_SRC( GRIDFIX_SOURCE_FILES "Source Files" )
	SRC_GRP(
		SOURCES
		#{
			"GridFixerPlugin.cpp"
		#}
	)
END_SRC( GRIDFIX_SOURCE_FILES "Source Files" )

add_library(
	gridfixer MODULE
	${GRIDFIX_SOURCE_FILES}
)

set_target_properties(
	gridfixer PROPERTIES
	PREFIX ""
	OUTPUT_NAME "vpGridFixer"
)

target_compile_definitions( gridfixer PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS )
target_include_directories( gridfixer PRIVATE "." )
target_use_jackpluginsdk( gridfixer "${SRCDIR}/sdk" )

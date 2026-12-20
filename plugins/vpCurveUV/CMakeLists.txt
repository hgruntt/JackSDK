cmake_minimum_required( VERSION 3.20 FATAL_ERROR )

include( "${SRCDIR}/sdk/JackPluginSDK.cmake" )

set( CURVEUV_SOURCE_FILES )
BEGIN_SRC( CURVEUV_SOURCE_FILES "Source Files" )
	SRC_GRP(
		SOURCES
		#{
			"CurveUVPlugin.cpp"
		#}
	)
END_SRC( CURVEUV_SOURCE_FILES "Source Files" )

add_library(
	curveuv MODULE
	${CURVEUV_SOURCE_FILES}
)

set_target_properties(
	curveuv PROPERTIES
	PREFIX ""
	OUTPUT_NAME "vpCurveUV"
)

target_compile_definitions( curveuv PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS )
target_include_directories( curveuv PRIVATE "." )
target_use_jackpluginsdk( curveuv "${SRCDIR}/sdk" )

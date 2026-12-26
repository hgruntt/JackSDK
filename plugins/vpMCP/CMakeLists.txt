cmake_minimum_required( VERSION 3.20 FATAL_ERROR )

include( "${SRCDIR}/sdk/JackPluginSDK.cmake" )

set( MCP_SOURCE_FILES )
BEGIN_SRC( MCP_SOURCE_FILES "Source Files" )
	SRC_GRP(
		SOURCES
		#{
			"MCPPlugin.cpp"
		#}
	)
END_SRC( MCP_SOURCE_FILES "Source Files" )

add_library(
	mcp MODULE
	${MCP_SOURCE_FILES}
)

set_target_properties(
	mcp PROPERTIES
	PREFIX ""
	OUTPUT_NAME "vpMCP"
)

target_compile_definitions( mcp PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN )
target_include_directories( mcp PRIVATE "." )
target_use_jackpluginsdk( mcp "${SRCDIR}/sdk" )
target_link_libraries( mcp PRIVATE ws2_32 )

if(NOT WIN32 OR NOT CITH_APP_ICON_ICO)
    return()
endif()

get_filename_component(_cith_title_icon "${CITH_APP_ICON_ICO}" ABSOLUTE)
if(NOT EXISTS "${_cith_title_icon}" OR IS_DIRECTORY "${_cith_title_icon}")
    return()
endif()

enable_language(RC)
# The Windows game window loads resource 1, but the toolkit's generic
# resource only attaches when the title target is the top-level project.
set(_cith_title_icon_rc "${CMAKE_CURRENT_BINARY_DIR}/cith-title-icon.rc")
configure_file("${CMAKE_CURRENT_LIST_DIR}/windows_title_icon.rc.in" "${_cith_title_icon_rc}" @ONLY)
target_sources(cat-eu_recomp PRIVATE "${_cith_title_icon_rc}")
set_source_files_properties("${_cith_title_icon_rc}" TARGET_DIRECTORY cat-eu_recomp
    PROPERTIES OBJECT_DEPENDS "${_cith_title_icon}")

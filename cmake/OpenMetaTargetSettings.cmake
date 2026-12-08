include_guard(GLOBAL)

include(GNUInstallDirs)

if(MSVC)
  # CMake normally puts /EHsc in CMAKE_CXX_FLAGS. Applying /EHs-c- on top
  # produces D9025 for each translation unit. Give the inherited exception
  # mode only to targets that use it. The core uses MSVC's default (off);
  # the optional DNG adapter sets /EHsc on its own source.
  foreach(_config IN ITEMS "" ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE})
    set(_flags CMAKE_CXX_FLAGS)
    set(_use_eh "$<AND:$<COMPILE_LANGUAGE:CXX>,$<NOT:$<BOOL:$<TARGET_PROPERTY:OPENMETA_NO_EXCEPTIONS>>>>")
    if(NOT _config STREQUAL "")
      string(TOUPPER "${_config}" _upper)
      set(_flags "CMAKE_CXX_FLAGS_${_upper}")
      set(_use_eh "$<AND:${_use_eh},$<CONFIG:${_config}>>")
    endif()
    string(REGEX MATCHALL "(^|[ \t])[-/]EH[ascr-]+" _eh_flags "${${_flags}}")
    foreach(_match IN LISTS _eh_flags)
      string(STRIP "${_match}" _eh)
      string(REPLACE "${_match}" " " ${_flags} "${${_flags}}")
      add_compile_options("$<${_use_eh}:${_eh}>")
    endforeach()
  endforeach()
endif()

# Keep compiler diagnostics private to the target, including targets that need
# different exception and RTTI settings (GoogleTest and the Python module).
function(openmeta_warnings_as_errors target_name)
  if(MSVC)
    target_compile_options(${target_name} PRIVATE /W4 /WX)
  else()
    target_compile_options(${target_name} PRIVATE -Werror -Wall -Wextra -Wpedantic)
  endif()
endfunction()

function(openmeta_apply_target_settings target_name)
  openmeta_warnings_as_errors(${target_name})
  target_compile_features(${target_name} PUBLIC cxx_std_20)
  target_include_directories(
    ${target_name}
    PUBLIC
      "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>"
      "$<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/generated/include>"
      "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
  )
  set_target_properties(${target_name} PROPERTIES CXX_EXTENSIONS OFF)

  if(WIN32)
    target_compile_definitions(${target_name} PRIVATE NOMINMAX)
  endif()

  if(MSVC)
    set_property(TARGET ${target_name} PROPERTY OPENMETA_NO_EXCEPTIONS ON)
    target_compile_options(${target_name} PRIVATE /GR-)
    target_compile_definitions(${target_name} PRIVATE _HAS_EXCEPTIONS=0)
  else()
    target_compile_options(
      ${target_name}
      PRIVATE
        -Wshadow
        -Wconversion
        -Wsign-conversion
        -fno-exceptions
        -fno-rtti
    )
  endif()
endfunction()

set(GSR2_CONVERT ${GFX}/vk_android/gsr2/gsr2_convert.comp)
set(GSR2_CONVERT_HEADER ${GEN}/gsr2_convert_words.h)
add_custom_command(OUTPUT ${GSR2_CONVERT_HEADER}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}
  COMMAND ${NX_GLSLC} -O --target-env=vulkan1.1 -mfmt=c ${GSR2_CONVERT} -o ${GSR2_CONVERT_HEADER}
  DEPENDS ${GSR2_CONVERT} VERBATIM)
add_custom_target(nx_gsr2_convert DEPENDS ${GSR2_CONVERT_HEADER})

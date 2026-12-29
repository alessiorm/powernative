set(D24S8_SHADER ${GFX}/vk_android/pack_d24s8.comp)
set(D24S8_HEADER ${GEN}/pack_d24s8_words.h)
add_custom_command(OUTPUT ${D24S8_HEADER}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}
  COMMAND ${NX_GLSLC} -O --target-env=vulkan1.1 -mfmt=c ${D24S8_SHADER} -o ${D24S8_HEADER}
  DEPENDS ${D24S8_SHADER} VERBATIM)
add_custom_target(nx_pack_d24s8 DEPENDS ${D24S8_HEADER})

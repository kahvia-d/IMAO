# Compile the small model once into the reader. The two platform packages
# need no loose, mutable model in addition to their verified CTC resources.
set(_field_onnx "${CMAKE_CURRENT_LIST_DIR}/coordinate_fields.onnx")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_field_onnx}")
file(SHA256 "${_field_onnx}" _field_id)
if(NOT _field_id STREQUAL "d88ade18a34ef1686fcfe16901cf50c4f276ba6431eed7b6f49167b753b8fe32")
    message(FATAL_ERROR "Incorrect coordinate field model (${_field_id})")
endif()
file(READ "${_field_onnx}" _field_hex HEX)
string(REGEX REPLACE "(..)" "0x\\1," _field_bytes "${_field_hex}")
string(REPEAT "0x..," 24 _field_line)
string(REGEX REPLACE "(${_field_line})" "\\1\n" _field_bytes "${_field_bytes}")
set(_field_source "${CMAKE_CURRENT_BINARY_DIR}/CoordinateFieldModel.cpp")
file(GENERATE OUTPUT "${_field_source}" CONTENT
"#include <cstddef>
namespace CoordinateFields {
alignas(64) extern const unsigned char kModel[] = {
${_field_bytes}
};
extern const std::size_t kModelSize = sizeof(kModel);
extern const char kModelSha256[] = \"${_field_id}\";
}
")
add_library(imao_coordinate_model STATIC "${_field_source}")
set_target_properties(imao_coordinate_model PROPERTIES POSITION_INDEPENDENT_CODE ON)
unset(_field_bytes)
unset(_field_hex)

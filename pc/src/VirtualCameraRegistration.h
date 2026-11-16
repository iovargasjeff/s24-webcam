#pragma once
#include <string>

namespace s24 {
bool register_virtual_camera(std::wstring& message);
bool unregister_virtual_camera(std::wstring& message);
bool smoke_test_virtual_camera_source(std::wstring& message);
}

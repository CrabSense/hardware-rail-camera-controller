#pragma once

#include <stdbool.h>
#include <stddef.h>

/* Giá trị ngay sau dấu hai chấm của khóa. Chuỗi có ngoặc kép hoặc số trần. */
bool json_field(const char *body, const char *key, char *out, size_t out_len);

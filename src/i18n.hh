#pragma once
#include <string>

namespace i18n {

void init(const std::string &lang_override);
const char *t(const char *key);

// True when the active language is Spanish (set by init()).
bool is_spanish();

} // namespace i18n

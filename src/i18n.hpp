#pragma once

namespace md {

enum class Lang { Zh, En };

void set_lang(Lang lang);
Lang lang();

const char* tr(const char* key);

}  // namespace md

// Each of our libraries has its own copy of the C++ library, and they hand streams to each other. That works if every
// copy has numbered the parts of a locale in the same order, which this one call does.
#include <locale>
static const std::locale& ready __attribute__((used)) = std::locale::classic();

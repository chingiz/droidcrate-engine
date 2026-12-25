// Written for droidcrate-engine: stands in for a header that Android's own build generates or keeps elsewhere.
#pragma once
#define FRIEND_TEST(suite, name) friend class suite##_##name##_Test

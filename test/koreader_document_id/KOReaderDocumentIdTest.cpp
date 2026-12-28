#include <HalStorage.h>
#include <gtest/gtest.h>

#include <cstdint>

#include "KOReaderDocumentId.h"

// A card error must give no id, never the id of part of the file.
TEST(KOReaderDocumentId, AFailedSeekOrReadGivesNoId) {
  fakeCard::file.assign(20000, 'x');
  ASSERT_FALSE(KOReaderDocumentId::calculate("/book.epub").empty());
  fakeCard::failSeekAt = 4096;
  EXPECT_EQ(KOReaderDocumentId::calculate("/book.epub"), "");
  fakeCard::failSeekAt = SIZE_MAX;
  fakeCard::failReadAt = 4096;
  for (const int result : {-1, 0, 100}) {
    fakeCard::failedRead = result;
    EXPECT_EQ(KOReaderDocumentId::calculate("/book.epub"), "") << result;
  }
}

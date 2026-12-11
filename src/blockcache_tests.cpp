// Copyright (C) 2023-2026 The Xaya developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "blockcache.hpp"

#include "testutils.hpp"

#include <mypp/connection.hpp>
#include <mypp/statement.hpp>
#include <mypp/tempdb.hpp>

#include <glog/logging.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <sstream>

namespace xayax
{
namespace
{

using testing::ElementsAre;

/** Environment variable holding the connection URL for the MySQL temp db.  */
constexpr const char* TEMPDB_ENV = "MYPP_TEST_TEMPDB";

/**
 * Produces a BlockData instance for use in testing, which has the given
 * height and a fake "hash" produced from the height.
 */
static BlockData
GetBlock (const uint64_t height)
{
  std::ostringstream hash;
  hash << "block " << height;

  BlockData res;
  res.height = height;
  res.hash = hash.str ();

  return res;
}

/**
 * Produces a range of consecutive blocks as per GetBlock.
 */
static std::vector<BlockData>
GetRange (const uint64_t start, const uint64_t count)
{
  std::vector<BlockData> res;
  for (uint64_t h = start; h < start + count; ++h)
    res.push_back (GetBlock (h));

  return res;
}

/* ************************************************************************** */

class InMemoryBlockStorageTests : public testing::Test
{

protected:

  InMemoryBlockStorage store;

};

TEST_F (InMemoryBlockStorageTests, RetrieveRange)
{
  store.Store (GetRange (10, 30));
  EXPECT_THAT (store.GetRange (10, 2),
               ElementsAre (GetBlock (10), GetBlock (11)));
  EXPECT_THAT (store.GetRange (15, 3),
               ElementsAre (GetBlock (15), GetBlock (16), GetBlock (17)));
  EXPECT_THAT (store.GetRange (39, 1), ElementsAre (GetBlock (39)));
}

TEST_F (InMemoryBlockStorageTests, NotFullRangeInStore)
{
  /* Block 14 is not in the store.  */
  store.Store (GetRange (10, 4));
  store.Store (GetRange (15, 10));

  EXPECT_THAT (store.GetRange (9, 1), ElementsAre ());
  EXPECT_THAT (store.GetRange (14, 1), ElementsAre ());
  EXPECT_THAT (store.GetRange (10, 5), ElementsAre ());
  EXPECT_THAT (store.GetRange (25, 1), ElementsAre ());
}

/* ************************************************************************** */

class BlockCacheChainTests : public testing::Test
{

private:

  InMemoryBlockStorage store;

protected:

  TestBaseChain base;
  BlockCacheChain chain;

  /** Blocks on our chain.  */
  std::vector<BlockData> blocks;

  BlockCacheChainTests ()
    : chain(base, store, 2)
  {
    blocks.push_back (base.SetGenesis (base.NewGenesis (0)));
    for (unsigned i = 0; i < 100; ++i)
      blocks.push_back (base.SetTip (base.NewBlock ()));

    /* By calling GetTipHeight (as is usually done regularly by the sync
       process), we make sure the block cache knows the current tip height
       for matters of determining which blocks to cache.  */
    EXPECT_EQ (chain.GetTipHeight (), blocks.back ().height);
  }

  /**
   * Returns the "correct" range of blocks from our stored list.
   */
  std::vector<BlockData>
  GetStoredRange (const uint64_t start, const uint64_t count) const
  {
    std::vector<BlockData> res;
    for (uint64_t h = start; res.size () < count; ++h)
      res.push_back (blocks[h]);
    return res;
  }

};

TEST_F (BlockCacheChainTests, UsesCacheWhenPossible)
{
  /* These two retrieve the blocks from the base chain and store them
     into the cache.  */
  EXPECT_EQ (chain.GetBlockRange (10, 5), GetStoredRange (10, 5));
  EXPECT_EQ (chain.GetBlockRange (20, 5), GetStoredRange (20, 5));
  EXPECT_EQ (base.GetBlockRangeCalls (), 2);

  /* These calls use the cache.  */
  EXPECT_EQ (chain.GetBlockRange (11, 2), GetStoredRange (11, 2));
  EXPECT_EQ (chain.GetBlockRange (20, 5), GetStoredRange (20, 5));
  EXPECT_EQ (base.GetBlockRangeCalls (), 2);

  /* This has blocks that are not yet cached.  */
  EXPECT_EQ (chain.GetBlockRange (15, 5), GetStoredRange (15, 5));
  EXPECT_EQ (base.GetBlockRangeCalls (), 3);

  /* Now they are cached (the full range from 10 to 24).  */
  EXPECT_EQ (chain.GetBlockRange (10, 15), GetStoredRange (10, 15));
  EXPECT_EQ (base.GetBlockRangeCalls (), 3);
}

TEST_F (BlockCacheChainTests, OnlyCachesAfterMinDepth)
{
  /* The cache is set up to only consider block ranges that have at least
     two more blocks confirming them.  */
  const uint64_t tip = chain.GetTipHeight ();

  /* These ranges will be cached.  */
  for (unsigned i = 0; i < 2; ++i)
    {
      EXPECT_EQ (chain.GetBlockRange (tip - 2, 1), GetStoredRange (tip - 2, 1));
      EXPECT_EQ (chain.GetBlockRange (tip - 12, 11),
                 GetStoredRange (tip - 12, 11));
      EXPECT_EQ (base.GetBlockRangeCalls (), 2);
    }

  /* These ranges end up too close to the tip.  */
  for (unsigned i = 0; i < 2; ++i)
    {
      EXPECT_EQ (chain.GetBlockRange (tip - 1, 1), GetStoredRange (tip - 1, 1));
      EXPECT_EQ (chain.GetBlockRange (tip - 2, 2), GetStoredRange (tip - 2, 2));
      EXPECT_EQ (base.GetBlockRangeCalls (), 4 + 2 * i);
    }
}

TEST_F (BlockCacheChainTests, RemembersHeightOfLastBlockInRange)
{
  /* These ranges go through the cache (one is retrieved from the base
     chain and stored, the other read back).  The height of their last
     blocks, from which a GSP would continue to sync, is known afterwards
     without asking the base chain.  */
  EXPECT_EQ (chain.GetBlockRange (10, 5), GetStoredRange (10, 5));
  EXPECT_EQ (chain.GetBlockRange (11, 2), GetStoredRange (11, 2));

  base.SetShouldThrow (true);
  EXPECT_EQ (chain.GetMainchainHeight (blocks[14].hash), 14);
  EXPECT_EQ (chain.GetMainchainHeight (blocks[12].hash), 12);
  EXPECT_EQ (chain.GetMainchainHeight (blocks[14].hash), 14);

  /* Other blocks are still looked up on the base chain.  */
  EXPECT_THROW (chain.GetMainchainHeight (blocks[11].hash), std::runtime_error);
  base.SetShouldThrow (false);
  EXPECT_EQ (chain.GetMainchainHeight (blocks[11].hash), 11);
  EXPECT_EQ (chain.GetMainchainHeight ("unknown"), -1);
}

TEST_F (BlockCacheChainTests, OnlyRemembersHeightsAfterMinDepth)
{
  /* With the minimum depth of two, the block two behind the tip is the last
     one that goes through the cache, and its height is remembered.  The
     block after it may still be reorged, so the base chain is asked.  */
  const uint64_t tip = chain.GetTipHeight ();
  EXPECT_EQ (chain.GetBlockRange (tip - 2, 1), GetStoredRange (tip - 2, 1));
  EXPECT_EQ (chain.GetBlockRange (tip - 1, 1), GetStoredRange (tip - 1, 1));

  base.SetTip (base.NewBlock (blocks[tip - 2].hash));
  EXPECT_EQ (chain.GetMainchainHeight (blocks[tip - 1].hash), -1);

  base.SetShouldThrow (true);
  EXPECT_EQ (chain.GetMainchainHeight (blocks[tip - 2].hash), tip - 2);
}

/* ************************************************************************** */

class MySqlBlockStorageTests : public testing::Test
{

private:

  /**
   * Gets the URL to use for the temp db.
   */
  static std::string
  GetTempDbUrl ()
  {
    const char* url = std::getenv (TEMPDB_ENV);
    CHECK (url != nullptr)
        << "Please set the environment variable '" << TEMPDB_ENV << "'"
        << " to a MySQL URL for use in tests";
    return url;
  }

protected:

  mypp::TempDb db;
  std::unique_ptr<MySqlBlockStorage> store;

  MySqlBlockStorageTests ()
    : db(GetTempDbUrl ())
  {
    db.Initialise ();
    db.Get ().Execute (R"(
      CREATE TABLE `cached_blocks` (
        `height` BIGINT UNSIGNED NOT NULL PRIMARY KEY,
        `data` MEDIUMBLOB NOT NULL
      );
    )");

    store = std::make_unique<MySqlBlockStorage> ();
    CHECK (store->Connect (GetTempDbUrl () + "/cached_blocks"));
  }

};

TEST_F (MySqlBlockStorageTests, Storage)
{
  store->Store (GetRange (10, 30));
  EXPECT_THAT (store->GetRange (10, 2),
               ElementsAre (GetBlock (10), GetBlock (11)));
  EXPECT_THAT (store->GetRange (15, 3),
               ElementsAre (GetBlock (15), GetBlock (16), GetBlock (17)));
  EXPECT_THAT (store->GetRange (39, 1), ElementsAre (GetBlock (39)));
  EXPECT_THAT (store->GetRange (100, 2), ElementsAre ());
  EXPECT_THAT (store->GetRange (8, 4),
               ElementsAre (GetBlock (10), GetBlock (11)));
}

TEST_F (MySqlBlockStorageTests, ReconnectsAfterLostConnection)
{
  /* Kills the storage's server-side session (every other session of our
     user is the storage's), as an idle reap or a server restart would.  */
  const auto killStorageSession = [this] ()
    {
      std::vector<int64_t> ids;
      {
        mypp::Statement stmt(*db.Get ());
        stmt.Prepare (0, R"(
          SELECT `id`
            FROM information_schema.processlist
            WHERE `user` = SUBSTRING_INDEX (CURRENT_USER (), '@', 1)
              AND `id` <> CONNECTION_ID ()
        )");
        stmt.Query ();
        while (stmt.Fetch ())
          ids.push_back (stmt.Get<int64_t> ("id"));
      }
      ASSERT_FALSE (ids.empty ());
      for (const auto id : ids)
        {
          mypp::Statement stmt(*db.Get ());
          stmt.Prepare (1, "KILL ?");
          stmt.Bind<int64_t> (0, id);
          stmt.Execute ();
        }
    };

  store->Store (GetRange (10, 5));
  EXPECT_THAT (store->GetRange (10, 2),
               ElementsAre (GetBlock (10), GetBlock (11)));

  /* Both reading and writing must work again on a fresh connection
     instead of failing forever.  Each is tried on a freshly killed
     session, so that each of them triggers the reconnect itself.  */
  killStorageSession ();
  EXPECT_THAT (store->GetRange (10, 2),
               ElementsAre (GetBlock (10), GetBlock (11)));

  killStorageSession ();
  store->Store (GetRange (20, 2));
  EXPECT_THAT (store->GetRange (20, 2),
               ElementsAre (GetBlock (20), GetBlock (21)));
}

TEST_F (MySqlBlockStorageTests, KeepsStoringAfterFailedInsert)
{
  db.Get ().Execute (R"(
    ALTER TABLE `cached_blocks`
      ADD CONSTRAINT CHECK (`height` <> 11)
  )");

  store->Store (GetRange (10, 3));
  EXPECT_THAT (store->GetRange (10, 3),
               ElementsAre (GetBlock (10), GetBlock (12)));
}

/* ************************************************************************** */

} // anonymous namespace
} // namespace xayax

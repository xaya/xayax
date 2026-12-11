// Copyright (C) 2021-2026 The Xaya developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "private/zmqpub.hpp"

#include "testutils.hpp"

#include <glog/logging.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace xayax
{
namespace
{

using testing::ElementsAre;

/**
 * Address for the ZMQ socket in tests.  While we could use some non-TCP
 * method here for testing, using TCP is closer to what will be used in
 * production (and doesn't really hurt us much).
 */
constexpr const char* ZMQ_ADDR = "tcp://127.0.0.1:49837";

class ZmqPubTests : public testing::Test
{

protected:

  ZmqPub pub;
  TestZmqSubscriber sub;

  ZmqPubTests ()
    : pub(ZMQ_ADDR), sub(ZMQ_ADDR)
  {
    /* Give the ZMQ publisher and subscriber some time to get connected
       before continuing with the test.  */
    SleepSome ();
  }

  ~ZmqPubTests ()
  {
    /* Sleep some time before destructing the ZMQ subscriber to make
       sure it would receive any unexpected extra messages.  */
    SleepSome ();
  }

  /**
   * Removes the base block data from the received messages.  Since most
   * tests don't care about them and instead are focused on moves, this
   * makes comparing to golden data easier.
   */
  static std::vector<Json::Value>
  WithoutBlock (const std::vector<Json::Value>& data)
  {
    std::vector<Json::Value> res;
    for (auto val : data)
      {
        val.removeMember ("block");
        res.push_back (std::move (val));
      }
    return res;
  }

  /**
   * Builds up the topic for a block-attach message.
   */
  static std::string
  Attach (const std::string& gameId)
  {
    return "game-block-attach json " + gameId;
  }

  /**
   * Builds up the topic for a block-detach message.
   */
  static std::string
  Detach (const std::string& gameId)
  {
    return "game-block-detach json " + gameId;
  }

  /**
   * Builds up the topic for a pending-move message.
   */
  static std::string
  Pending (const std::string& gameId)
  {
    return "game-pending-move json " + gameId;
  }

  /**
   * Builds up a move-data instance from the given data.
   */
  static MoveData
  Move (const std::string& ns, const std::string& name, const std::string& txid,
        const std::string& mv)
  {
    MoveData res;
    res.ns = ns;
    res.name = name;
    res.txid = txid;
    res.mv = mv;
    return res;
  }

};

TEST_F (ZmqPubTests, BaseBlockData)
{
  BlockData blk;
  blk.hash = "abc";
  blk.parent = "def";
  blk.height = 10;
  blk.rngseed = "abcdef";
  blk.metadata = ParseJson (R"({"x": 42})");

  pub.TrackGame ("game");
  pub.SendBlockAttach (blk, "", std::nullopt);

  blk.rngseed = "00";
  blk.metadata = Json::Value ();
  pub.SendBlockDetach (blk, "", std::nullopt);

  EXPECT_THAT (sub.AwaitMessages (Attach ("game"), 1), ElementsAre (
    ParseJson (R"(
      {
        "block":
          {
            "hash": "abc",
            "parent": "def",
            "height": 10,
            "rngseed": "abcdef",
            "x": 42
          },
        "admin": [],
        "moves": []
      }
    )")
  ));

  EXPECT_THAT (sub.AwaitMessages (Detach ("game"), 1), ElementsAre (
    ParseJson (R"(
      {
        "block":
          {
            "hash": "abc",
            "parent": "def",
            "height": 10,
            "rngseed": "00"
          },
        "admin": [],
        "moves": []
      }
    )")
  ));
}

TEST_F (ZmqPubTests, ReqToken)
{
  BlockData blk;

  pub.TrackGame ("game");
  pub.SendBlockAttach (blk, "", std::nullopt);
  pub.SendBlockAttach (blk, "token", std::nullopt);

  EXPECT_THAT (WithoutBlock (sub.AwaitMessages (Attach ("game"), 2)),
               ElementsAre (
    ParseJson (R"(
      {
        "admin": [],
        "moves": []
      }
    )"),
    ParseJson (R"(
      {
        "reqtoken": "token",
        "admin": [],
        "moves": []
      }
    )")
  ));
}

TEST_F (ZmqPubTests, MovesAndAdmin)
{
  BlockData blk;
  blk.moves.push_back (Move ("g", "game", "cmd1", R"(
    {
      "cmd": "abc",
      "g": {"game": "ignored"}
    }
  )"));
  blk.moves.push_back (Move ("p", "domob", "mv1", R"(
    {
      "g": {"game": ""},
      "cmd": "ignored"
    }
  )"));
  blk.moves.push_back (Move ("g", "game", "cmd2", R"(
    {
      "cmd": null
    }
  )"));
  blk.moves.push_back (Move ("p", "andy", "mv2", R"(
    {
      "g": {"game": [1, 2, 3]}
    }
  )"));
  blk.moves.push_back (Move ("p", "domob", "mv3", R"(
    {
      "g": {"game": null}
    }
  )"));

  pub.TrackGame ("game");
  pub.SendBlockAttach (blk, "", std::nullopt);

  EXPECT_THAT (WithoutBlock (sub.AwaitMessages (Attach ("game"), 1)),
               ElementsAre (
    ParseJson (R"(
      {
        "admin":
          [
            {
              "txid": "cmd1",
              "cmd": "abc",
              "burnt": 0
            },
            {
              "txid": "cmd2",
              "cmd": null,
              "burnt": 0
            }
          ],
        "moves":
          [
            {
              "txid": "mv1",
              "name": "domob",
              "move": "",
              "burnt": 0
            },
            {
              "txid": "mv2",
              "name": "andy",
              "move": [1, 2, 3],
              "burnt": 0
            },
            {
              "txid": "mv3",
              "name": "domob",
              "move": null,
              "burnt": 0
            }
          ]
      }
    )")
  ));
}

TEST_F (ZmqPubTests, MoveMetadata)
{
  BlockData blk;

  MoveData mv = Move ("g", "game", "cmd", R"(
    {
      "cmd": 42
    }
  )");
  mv.burns.emplace ("game", 5);
  mv.metadata = ParseJson (R"(
    {
      "meta": "?",
      "data": "!"
    }
  )");
  blk.moves.push_back (mv);

  mv = Move ("p", "domob", "mv", R"(
    {
      "g": {"game": "x"}
    }
  )");
  mv.burns.emplace ("foo", 42);
  mv.burns.emplace ("game", 100);
  mv.metadata = ParseJson (R"(
    {
      "meta": "?",
      "data": "!"
    }
  )");
  blk.moves.push_back (mv);

  pub.TrackGame ("game");
  pub.SendBlockAttach (blk, "", std::nullopt);

  EXPECT_THAT (WithoutBlock (sub.AwaitMessages (Attach ("game"), 1)),
               ElementsAre (
    ParseJson (R"(
      {
        "admin":
          [
            {
              "txid": "cmd",
              "cmd": 42,
              "meta": "?",
              "data": "!",
              "burnt": 5
            }
          ],
        "moves":
          [
            {
              "txid": "mv",
              "name": "domob",
              "move": "x",
              "meta": "?",
              "data": "!",
              "burnt": 100
            }
          ]
      }
    )")
  ));
}

TEST_F (ZmqPubTests, InvalidMoveStrings)
{
  BlockData blk;

  blk.moves.push_back (Move ("p", "domob", "", "invalid JSON"));
  blk.moves.push_back (Move ("p", "domob", "", "null"));
  blk.moves.push_back (Move ("p", "domob", "", R"(
    {
      "no": "move"
    }
  )"));
  blk.moves.push_back (Move ("p", "domob", "", R"(
    {
      "x": 1,
      "g": {"game": "foo"},
      "x": 2
    }
  )"));
  blk.moves.push_back (Move ("p", "domob", "", R"(
    {
      "g": {"game": "foo"},
      "g": {}
    }
  )"));
  blk.moves.push_back (Move ("p", "domob", "", R"(
    {
      "g": {"game": "foo", "game": "bar"}
    }
  )"));

  blk.moves.push_back (Move ("g", "game", "", "invalid JSON"));
  blk.moves.push_back (Move ("g", "game", "", "null"));
  blk.moves.push_back (Move ("g", "game", "", R"(
    {
      "no": "command"
    }
  )"));
  blk.moves.push_back (Move ("g", "game", "", R"(
    {
      "cmd": "foo",
      "cmd": "bar"
    }
  )"));

  pub.TrackGame ("game");
  pub.SendBlockAttach (blk, "", std::nullopt);

  EXPECT_THAT (WithoutBlock (sub.AwaitMessages (Attach ("game"), 1)),
               ElementsAre (
    ParseJson (R"(
      {
        "admin": [],
        "moves": []
      }
    )")
  ));
}

TEST_F (ZmqPubTests, TrackedGames)
{
  const auto mv = Move ("p", "domob", "move", R"(
    {
      "cmd": "ignored",
      "g":
        {
          "foo": 42,
          "bar": {"x": true}
        }
    }
  )");
  const auto cmdFoo = Move ("g", "foo", "cmd1", R"(
    {
      "cmd": "foo cmd",
      "g": {"foo": "ignored"}
    }
  )");
  const auto cmdBar = Move ("g", "bar", "cmd2", R"(
    {
      "cmd": "bar cmd",
      "g": {"bar": "ignored"}
    }
  )");

  BlockData blk;
  blk.moves = {mv};

  pub.SendBlockAttach (blk, "", std::nullopt);
  /* No games are tracked so far.  */

  pub.TrackGame ("foo");
  /* Verify in-depth tracking by simulating a second GSP joining and
     leaving again.  This should leave foo still tracked.  */
  pub.TrackGame ("foo");
  pub.UntrackGame ("foo");
  pub.SendBlockAttach (blk, "", std::nullopt);

  pub.TrackGame ("bar");
  blk.moves = {mv, cmdFoo, cmdBar};
  pub.SendBlockAttach (blk, "", std::nullopt);

  pub.UntrackGame ("foo");
  /* An extra untrack is harmless (and does not do anything).  */
  pub.UntrackGame ("foo");
  blk.moves = {cmdFoo, cmdBar};
  pub.SendBlockAttach (blk, "", std::nullopt);

  EXPECT_THAT (WithoutBlock (sub.AwaitMessages (Attach ("foo"), 2)),
               ElementsAre (
    ParseJson (R"(
      {
        "admin": [],
        "moves":
          [
            {
              "txid": "move",
              "name": "domob",
              "move": 42,
              "burnt": 0
            }
          ]
      }
    )"),
    ParseJson (R"(
      {
        "admin":
          [
            {
              "txid": "cmd1",
              "cmd": "foo cmd",
              "burnt": 0
            }
          ],
        "moves":
          [
            {
              "txid": "move",
              "name": "domob",
              "move": 42,
              "burnt": 0
            }
          ]
      }
    )")
  ));

  EXPECT_THAT (WithoutBlock (sub.AwaitMessages (Attach ("bar"), 2)),
               ElementsAre (
    ParseJson (R"(
      {
        "admin":
          [
            {
              "txid": "cmd2",
              "cmd": "bar cmd",
              "burnt": 0
            }
          ],
        "moves":
          [
            {
              "txid": "move",
              "name": "domob",
              "move": {"x": true},
              "burnt": 0
            }
          ]
      }
    )"),
    ParseJson (R"(
      {
        "admin":
          [
            {
              "txid": "cmd2",
              "cmd": "bar cmd",
              "burnt": 0
            }
          ],
        "moves": []
      }
    )")
  ));
}

TEST_F (ZmqPubTests, OnlySpecifiedGame)
{
  const std::string foo = "foo";
  const std::string bar = "bar";

  BlockData blk;
  blk.moves = {Move ("p", "domob", "move", R"({"g": {"foo": 1, "bar": 2}})")};

  /* A game that is not tracked gets nothing, even if asked for.  */
  pub.TrackGame (foo);
  pub.SendBlockAttach (blk, "token", bar);

  /* Otherwise, just the game specified is notified.  The subscriber
     verifies that no other messages are received.  */
  pub.TrackGame (bar);
  pub.SendBlockAttach (blk, "token", foo);
  pub.SendBlockDetach (blk, "token", bar);

  auto expected = ParseJson (R"(
    {
      "reqtoken": "token",
      "admin": [],
      "moves": [{"txid": "move", "name": "domob", "move": 1, "burnt": 0}]
    }
  )");
  EXPECT_THAT (WithoutBlock (sub.AwaitMessages (Attach (foo), 1)),
               ElementsAre (expected));
  expected["moves"][0]["move"] = 2;
  EXPECT_THAT (WithoutBlock (sub.AwaitMessages (Detach (bar), 1)),
               ElementsAre (expected));
}

TEST_F (ZmqPubTests, TokenTracking)
{
  BlockData blk;
  blk.hash = "blk";
  blk.parent = "parent";
  blk.height = 10;

  const auto mv = Move ("p", "domob", "txid", R"(
    {
      "g": {"token-game": 42}
    }
  )");

  /* No games are tracked so far.  */
  pub.SendBlockAttach (blk, "", std::nullopt);
  pub.SendPendingMoves ({mv});

  pub.TrackGame ("token-game", "token1");
  pub.SendPendingMoves ({mv});
  EXPECT_THAT (sub.AwaitMessages (Pending ("token-game"), 1), ElementsAre (
    ParseJson (R"(
      [
        {
          "txid": "txid",
          "name": "domob",
          "move": 42,
          "burnt": 0
        }
      ]
    )")
  ));

  pub.SendBlockAttach (blk, "", std::nullopt);
  EXPECT_EQ (sub.AwaitMessages (Attach ("token-game"), 1).size (), 1);

  /* Adding the same token again is idempotent.  */
  pub.TrackGame ("token-game", "token1");
  pub.SendBlockAttach (blk, "", std::nullopt);
  EXPECT_EQ (sub.AwaitMessages (Attach ("token-game"), 1).size (), 1);

  /* The game remains active as long as one token remains registered.  */
  pub.TrackGame ("token-game", "token2");
  pub.UntrackGame ("token-game", "token1");
  pub.SendBlockAttach (blk, "", std::nullopt);
  EXPECT_EQ (sub.AwaitMessages (Attach ("token-game"), 1).size (), 1);

  /* Removing an unknown token is idempotent.  */
  pub.UntrackGame ("token-game", "unknown");
  pub.SendBlockAttach (blk, "", std::nullopt);
  EXPECT_EQ (sub.AwaitMessages (Attach ("token-game"), 1).size (), 1);

  /* Legacy depth tracking and tokens are independent.  */
  pub.TrackGame ("token-game");
  pub.UntrackGame ("token-game", "token2");
  pub.SendBlockAttach (blk, "", std::nullopt);
  EXPECT_EQ (sub.AwaitMessages (Attach ("token-game"), 1).size (), 1);

  /* Removing the last tracking source makes the game inactive.  */
  pub.UntrackGame ("token-game");
  pub.SendBlockAttach (blk, "", std::nullopt);
}

TEST_F (ZmqPubTests, PendingMoves)
{
  const auto mv1 = Move ("p", "domob", "txid", R"(
    {
      "cmd": "ignored",
      "g":
        {
          "foo": 42,
          "bar": []
        }
    }
  )");
  const auto mv2 = Move ("p", "andy", "txid", R"(
    {
      "g":
        {
          "foo": -42,
          "baz": "test"
        }
    }
  )");

  pub.SendPendingMoves ({mv1, mv2});
  /* No games are tracked so far.  */

  pub.TrackGame ("foo");
  pub.TrackGame ("bar");
  pub.SendPendingMoves ({mv1, mv2});

  EXPECT_THAT (sub.AwaitMessages (Pending ("foo"), 1), ElementsAre (
    ParseJson (R"(
      [
        {
          "txid": "txid",
          "name": "domob",
          "move": 42,
          "burnt": 0
        },
        {
          "txid": "txid",
          "name": "andy",
          "move": -42,
          "burnt": 0
        }
      ]
    )")
  ));

  EXPECT_THAT (sub.AwaitMessages (Pending ("bar"), 1), ElementsAre (
    ParseJson (R"(
      [
        {
          "txid": "txid",
          "name": "domob",
          "move": [],
          "burnt": 0
        }
      ]
    )")
  ));
}

} // anonymous namespace
} // namespace xayax

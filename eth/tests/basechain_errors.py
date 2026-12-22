#!/usr/bin/env python3

# Copyright (C) 2026 The Xaya developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.

"""
Tests that errors returned by the EVM node for the entries of a batch request
(e.g. because of a rate limit) are handled gracefully.
"""


import ethtest

from xayax.rpcproxy import Proxy
from xayax.testcase import ZmqSubscriber

import jsonrpclib

import time


class FastUpdateFixture (ethtest.Fixture):
  """
  Extended fixture class that sets a smaller update-timeout value
  for Xaya X so the test runs faster (even if we wait for multiple
  timeouts to occur).
  """

  # The reduced update timeout value we use in ms.
  TIMEOUT_MS = 100

  def getXayaXExtraArgs (self):
    return ["--xayax_update_timeout_ms=%d" % self.TIMEOUT_MS]


if __name__ == "__main__":
  with FastUpdateFixture () as f:
    f.env.register ("p", "domob")
    f.generate (1)

    proxyPort = next (f.portgen)
    proxy = Proxy (("localhost", proxyPort), f.env.evm.rpcurl)
    with proxy.run ():
      # Restart Xaya X, so that it connects through the proxy.
      f.env.xnode.stop ()
      f.env.xnode.start (f.env.contracts.registry.address,
                         "http://localhost:%d" % proxyPort,
                         ws=f.env.evm.wsurl,
                         watchForPending=[f.env.contracts.registry.address])

      sub = ZmqSubscriber (f.zmqCtx, f.env.getXRpcUrl (), "game")
      sub.subscribe ("game-block-attach")
      sub.subscribe ("game-pending-move")
      with sub.run ():
        xrpc = jsonrpclib.ServerProxy (f.env.getXRpcUrl ())

        before = f.generate (10)
        f.waitForZmqTip (sub, before[-1])

        # While requests fail, wait at least for some forced updates to happen
        # and also trigger a request for blocks through the RPC interface.
        proxy.enableBatchErrors ()
        after = f.generate (10)
        time.sleep (5e-3 * f.TIMEOUT_MS)
        f.assertRaises (xrpc.game_sendupdates, gameid="game",
                        fromblock=before[0])
        f.assertEqual (xrpc.getblockchaininfo ()["bestblockhash"], before[-1])

        proxy.fixup ()
        f.assertZmqBlocks (sub, "attach", after)

        # The transactions in the mempool are requested as a batch, too.
        txid = f.sendMove ("p/domob", {"g": {"game": "foo"}})
        sub.receive ()
        proxy.enableBatchErrors ()
        f.assertRaises (xrpc.getrawmempool)
        proxy.fixup ()
        f.assertEqual (xrpc.getrawmempool (), [txid])

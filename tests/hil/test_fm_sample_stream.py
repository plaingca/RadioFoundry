# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 AETV contributors
import pytest

from rfoundry_hil import skip


@pytest.mark.feature("fm_sample_stream")
def test_sample_stream_identify(radio):
    if "FM_SAMPLE_STREAM" not in radio.features():
        skip("not_built", "built without FM_SAMPLE_STREAM")
    status, data = radio.link.request(0x25, bytes([0]))
    assert status == 0 and data == b"FM25\x02"


@pytest.mark.feature("fm_rx_filter_bypass")
def test_sample_stream_bypass_report(radio):
    if "FM_RX_FILTER_BYPASS" not in radio.features():
        skip("not_built", "built without FM_RX_FILTER_BYPASS")
    _, data = radio.link.request(0x25, bytes([16]))
    assert len(data) == 19
    if not data[0] & 1:
        skip("no_hw", "this board or RF section does not offer upstream filter bypass")
    assert data[0] & ~7 == 0

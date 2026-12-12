"""The memory budget and allocator must address the same CUDA device."""
import os
import unittest
from unittest.mock import patch

import torch

from model import cap_gpu


class GpuMemoryCap(unittest.TestCase):
    @patch.dict(os.environ, TEXT_MASK_GPU_SHARE='0.5')
    def test_default_scoring_device_and_explicit_ordinals(self):
        for selected, expected in [(torch.device('cuda'), 2), (torch.device('cuda:0'), torch.device('cuda:0')), (1, 1)]:
            with self.subTest(device=selected), \
                    patch.object(torch.cuda, 'current_device', return_value=2), \
                    patch.object(torch.cuda, 'mem_get_info', return_value=(3 << 30, 4 << 30)) as info, \
                    patch.object(torch.cuda, 'set_per_process_memory_fraction') as limit:
                self.assertEqual(cap_gpu(selected), 2 << 30)
                info.assert_called_once_with(expected)
                limit.assert_called_once_with(.5, expected)

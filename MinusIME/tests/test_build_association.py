import unittest
from io import BytesIO

import numpy as np

from tools.build_association import articles, count, tokenize


class AssociationBuilderTest(unittest.TestCase):
    def test_boundaries(self):
        xml = """<mediawiki xmlns="urn:test">
        <page><ns>1</ns><revision><text>跳过</text></revision></page>
        <page><ns>0</ns><revision><text>[[中國]]人，中文甲文</text></revision></page>
        </mediawiki>"""
        pages = articles(BytesIO(xml.encode()))
        tokens = tokenize(["中", "中国", "人", "文"], pages, 7)
        self.assertEqual(tokens.tolist(), [2, 3, 0, 1, 4, 0, 4, 0])

    def test_pruning(self):
        tokens = [1, 2, 3, 0] * 5 + [1, 2, 4, 0] * 3
        rows, edges = count(np.array(tokens, dtype=np.uint32), 3, 10)
        self.assertEqual(rows.tolist(), [[1, 2, 0, 8]])
        self.assertEqual(edges.tolist(), [[3, 5]])
        tokens = [1, 34, 0] + [t for i in range(2, 35) for t in [1, i, 0] * 4]
        rows, edges = count(np.array(tokens, dtype=np.uint32), 2, 100)
        self.assertEqual(rows.tolist(), [[0, 1, 0, 133]])
        self.assertEqual(len(edges), 32)
        self.assertEqual(edges[-1].tolist(), [34, 5])

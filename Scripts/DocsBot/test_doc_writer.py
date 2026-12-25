import unittest

from doc_writer import update_toc


class UpdateTocTests(unittest.TestCase):
    def test_heading_with_em_dash_and_inline_code_preserves_both_spaces(self):
        document = "## 목차\n\n---\n\n## 1. 서버 시작 — `StartServer`\n"
        updated = update_toc(document)
        self.assertIn("1. [서버 시작 — `StartServer`](#1-서버-시작--startserver)", updated)

    def test_heading_without_punctuation_keeps_existing_anchor(self):
        document = "## 목차\n\n---\n\n## 2. 세션 조회\n"
        updated = update_toc(document)
        self.assertIn("2. [세션 조회](#2-세션-조회)", updated)

    def test_heading_with_consecutive_spaces_keeps_each_hyphen(self):
        document = "## 목차\n\n---\n\n## 3. 세션  관리\n"
        updated = update_toc(document)
        self.assertIn("3. [세션  관리](#3-세션--관리)", updated)


if __name__ == "__main__":
    unittest.main()

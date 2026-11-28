# -*- coding: utf-8 -*-
"""生成 xlsx 名单测试样本。

手工拼 SpreadsheetML，而不是用 openpyxl：这样能精确控制合并单元格、
共享字符串分段、内联字符串、公式缓存值、数字格式这些坑，
样本本身就是"别家生成器可能吐出来什么"的复现。

用法：python tools/mk_roster_xlsx.py [输出目录]
"""
import io
import os
import sys
import zipfile

NS_MAIN = "http://schemas.openxmlformats.org/spreadsheetml/2006/main"
NS_REL = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
NS_PKG = "http://schemas.openxmlformats.org/package/2006/relationships"

CONTENT_TYPES = """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>
<Default Extension="xml" ContentType="application/xml"/>
<Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/>
{sheet_overrides}
<Override PartName="/xl/sharedStrings.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sharedStrings+xml"/>
<Override PartName="/xl/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml"/>
</Types>
"""

ROOT_RELS = """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="%s">
<Relationship Id="rId1" Type="%s/officeDocument" Target="xl/workbook.xml"/>
</Relationships>
""" % (NS_PKG, NS_REL)


def workbook_xml(sheets):
    items = "".join(
        '<sheet name="%s" sheetId="%d" r:id="rId%d"/>' % (name, i + 1, i + 1)
        for i, name in enumerate(sheets)
    )
    return (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
        '<workbook xmlns="%s" xmlns:r="%s"><sheets>%s</sheets></workbook>'
        % (NS_MAIN, NS_REL, items)
    )


def workbook_rels(n):
    rels = "".join(
        '<Relationship Id="rId%d" Type="%s/worksheet" Target="worksheets/sheet%d.xml"/>'
        % (i + 1, NS_REL, i + 1)
        for i in range(n)
    )
    rels += '<Relationship Id="rId%d" Type="%s/sharedStrings" Target="sharedStrings.xml"/>' % (n + 1, NS_REL)
    rels += '<Relationship Id="rId%d" Type="%s/styles" Target="styles.xml"/>' % (n + 2, NS_REL)
    return (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
        '<Relationships xmlns="%s">%s</Relationships>' % (NS_PKG, rels)
    )


def sst_xml(items):
    body = "".join("<si><t xml:space=\"preserve\">%s</t></si>" % t for t in items)
    return (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
        '<sst xmlns="%s" count="%d" uniqueCount="%d">%s</sst>'
        % (NS_MAIN, len(items), len(items), body)
    )


STYLES = """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<styleSheet xmlns="%s">
<numFmts count="1"><numFmt numFmtId="164" formatCode="000000"/></numFmts>
<fonts count="1"><font><sz val="11"/><name val="宋体"/></font></fonts>
<fills count="1"><fill><patternFill patternType="none"/></fill></fills>
<borders count="1"><border/></borders>
<cellStyleXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/></cellStyleXfs>
<cellXfs count="3">
<xf numFmtId="0" fontId="0" fillId="0" borderId="0" xfId="0"/>
<xf numFmtId="164" fontId="0" fillId="0" borderId="0" xfId="0" applyNumberFormat="1"/>
<xf numFmtId="14" fontId="0" fillId="0" borderId="0" xfId="0" applyNumberFormat="1"/>
</cellXfs>
</styleSheet>
""" % NS_MAIN


def sheet_xml(rows, merges=None, dimension=None):
    return (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
        '<worksheet xmlns="%s" xmlns:r="%s">%s<sheetData>%s</sheetData>%s</worksheet>'
        % (
            NS_MAIN,
            NS_REL,
            ('<dimension ref="%s"/>' % dimension) if dimension else "",
            "".join(rows),
            merges or "",
        )
    )


def cell(ref, value, t=None, s=None, formula=None):
    attrs = ' r="%s"' % ref
    if t:
        attrs += ' t="%s"' % t
    if s is not None:
        attrs += ' s="%d"' % s
    inner = ""
    if formula:
        inner += "<f>%s</f>" % formula
    if t == "inlineStr":
        inner += '<is><t xml:space="preserve">%s</t></is>' % value
    else:
        inner += "<v>%s</v>" % value
    return "<c%s>%s</c>" % (attrs, inner)


def write_xlsx(path, sheets, sst, sheet_bodies):
    """sheets: 工作表名列表；sheet_bodies: 每张表的 XML。"""
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        overrides = "".join(
            '<Override PartName="/xl/worksheets/sheet%d.xml" '
            'ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/>'
            % (i + 1)
            for i in range(len(sheets))
        )
        z.writestr("[Content_Types].xml", CONTENT_TYPES.format(sheet_overrides=overrides))
        z.writestr("_rels/.rels", ROOT_RELS)
        z.writestr("xl/workbook.xml", workbook_xml(sheets))
        z.writestr("xl/_rels/workbook.xml.rels", workbook_rels(len(sheets)))
        z.writestr("xl/styles.xml", STYLES)
        z.writestr("xl/sharedStrings.xml", sst_xml(sst))
        for i, body in enumerate(sheet_bodies):
            z.writestr("xl/worksheets/sheet%d.xml" % (i + 1), body)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "tools/fixtures"
    os.makedirs(out, exist_ok=True)

    # 1) 最普通：共享字符串 + 表头
    sst = ["班级", "学号", "姓名", "IP", "机号",
           "计算机1班", "S001", "张三", "192.168.10.3", "PC-01",
           "计算机1班", "S002", "李四", "192.168.10.4", "PC-02"]
    rows = [
        '<row r="1">' + "".join(cell("%s1" % c, str(i), t="s") for i, c in enumerate("ABCDE")) + "</row>",
        '<row r="2">' + "".join(cell("%s2" % c, str(5 + i), t="s") for i, c in enumerate("ABCDE")) + "</row>",
        '<row r="3">' + "".join(cell("%s3" % c, str(10 + i), t="s") for i, c in enumerate("ABCDE")) + "</row>",
    ]
    write_xlsx(os.path.join(out, "roster-basic.xlsx"), ["名单"], sst, [sheet_xml(rows, dimension="A1:E3")])

    # 2) 班级列纵向合并：A2:A4 只有 A2 有值
    sst2 = ["班级", "学号", "姓名", "IP", "机号",
            "计算机2班", "王五", "192.168.10.5", "PC-03",
            "赵六", "192.168.10.6", "PC-04",
            "孙七", "192.168.10.7", "PC-05"]
    rows2 = [
        '<row r="1">' + "".join(cell("%s1" % c, str(i), t="s") for i, c in enumerate("ABCDE")) + "</row>",
        '<row r="2">' + cell("A2", "5", t="s") + cell("B2", "S101", t="str") +
        cell("C2", "王五", t="inlineStr") + cell("D2", "192.168.10.5", t="inlineStr") + cell("E2", "PC-03", t="inlineStr") + "</row>",
        '<row r="3">' + cell("B3", "S102", t="inlineStr") + cell("C3", "赵六", t="inlineStr") +
        cell("D3", "192.168.10.6", t="inlineStr") + cell("E3", "PC-04", t="inlineStr") + "</row>",
        '<row r="4">' + cell("B4", "S103", t="inlineStr") + cell("C4", "孙七", t="inlineStr") +
        cell("D4", "192.168.10.7", t="inlineStr") + cell("E4", "PC-05", t="inlineStr") + "</row>",
    ]
    merges = '<mergeCells count="1"><mergeCell ref="A2:A4"/></mergeCells>'
    write_xlsx(os.path.join(out, "roster-merged.xlsx"), ["名单"], sst2,
               [sheet_xml(rows2, merges=merges, dimension="A1:E4")])

    # 3) 数字学号（000000 格式）+ 日期序列号 + 公式缓存值
    sst3 = ["班级", "学号", "姓名", "IP", "机号",
            "计算机3班", "周一", "192.168.10.8", "PC-06",
            "吴二", "192.168.10.9", "PC-07"]
    rows3 = [
        '<row r="1">' + "".join(cell("%s1" % c, str(i), t="s") for i, c in enumerate("ABCDE")) + "</row>",
        # 学号 1 → 格式 164（000000）应为 000001；机号列塞日期序列号 46384 → 2026-12-01
        '<row r="2">' + cell("A2", "5", t="s") + cell("B2", "1", s=1) +
        cell("C2", "周一", t="inlineStr") + cell("D2", "192.168.10.8", t="inlineStr") +
        cell("E2", "46384", s=2) + "</row>",
        # 学号 2.0E7 之类会走通用格式；姓名用公式缓存值
        '<row r="3">' + cell("B3", "120034", s=1) + cell("C3", "吴二", t="str", formula='"吴"&amp;"二"') +
        cell("D3", "192.168.10.9", t="inlineStr") + cell("E3", "PC-07", t="inlineStr") + "</row>",
    ]
    write_xlsx(os.path.join(out, "roster-numeric.xlsx"), ["名单"], sst3,
               [sheet_xml(rows3, dimension="A1:E3")])

    # 4) 共享字符串里一个姓名被拆成两段 + 空行 + 多余列
    sst4 = ["班级", "学号", "姓名", "IP", "机号", "备注",
            "计算机4班", "郑", "十", "192.168.10.10", "PC-08", "走读"]
    rows4 = [
        '<row r="1">' + "".join(cell("%s1" % c, str(i), t="s") for i, c in enumerate("ABCDEF")) + "</row>",
        '<row r="2">' + cell("A2", "6", t="s") + cell("B2", "S201", t="inlineStr") +
        '<c r="C2" t="s"><v>7</v></c>' +   # 占位，实际下面手工拼富文本
        cell("D2", "192.168.10.10", t="inlineStr") + cell("E2", "PC-08", t="inlineStr") +
        cell("F2", "走读", t="s") + "</row>",
        '<row r="4">' + cell("B4", "", t="inlineStr") + "</row>",   # 空行，应被跳过
        '<row r="5">' + cell("A5", "", t="inlineStr") + "</row>",
    ]
    # 富文本：第 8 个 <si> 用两段 <r><t>
    xml = sst_xml(sst4)
    rich = "<si><r><rPr><b/></rPr><t>郑</t></r><r><t>十</t></r></si>"
    # 把索引 7 的 <si><t>郑</t></si> 换成富文本
    import re
    xml = re.sub(r"<si><t[^>]*>郑</t></si>", rich, xml)
    sheet4 = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
        '<worksheet xmlns="%s" xmlns:r="%s"><sheetData>%s</sheetData></worksheet>'
        % (NS_MAIN, NS_REL, "".join(rows4))
    )
    with zipfile.ZipFile(os.path.join(out, "roster-richtext.xlsx"), "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("[Content_Types].xml", CONTENT_TYPES.format(
            sheet_overrides='<Override PartName="/xl/worksheets/sheet1.xml" '
                            'ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/>'))
        z.writestr("_rels/.rels", ROOT_RELS)
        z.writestr("xl/workbook.xml", workbook_xml(["名单"]))
        z.writestr("xl/_rels/workbook.xml.rels", workbook_rels(1))
        z.writestr("xl/styles.xml", STYLES)
        z.writestr("xl/sharedStrings.xml", xml)
        z.writestr("xl/worksheets/sheet1.xml", sheet4)

    # 5) 第一张是封面，第二张才是名单
    sst5 = ["封面", "姓名", "学号", "班级", "IP",
            "钱八", "S301", "计算机5班", "192.168.10.11"]
    cover = ['<row r="1">' + cell("A1", "0", t="s") + "</row>"]
    data = [
        '<row r="1">' + "".join(cell("%s1" % c, str(i + 1), t="s") for i, c in enumerate("ABCD")) + "</row>",
        '<row r="2">' + "".join(cell("%s2" % c, str(i + 5), t="s") for i, c in enumerate("ABCD")) + "</row>",
    ]
    write_xlsx(os.path.join(out, "roster-multisheet.xlsx"), ["封面", "名单"], sst5,
               [sheet_xml(cover, dimension="A1:A1"), sheet_xml(data, dimension="A1:D2")])

    for f in sorted(os.listdir(out)):
        if f.endswith(".xlsx"):
            print("%-26s %6d bytes" % (f, os.path.getsize(os.path.join(out, f))))


if __name__ == "__main__":
    main()

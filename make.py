"""Writes a test book for crosspoint-reader issue 2598: many chapters, every paragraph tagged BOOK-chapter-paragraph so a screenshot names its page.
usage: python3 make.py . bookmark-test 4 8000"""
import os, sys, zipfile

out, name, chapters, size = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
CONTAINER = ('<?xml version="1.0"?><container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
             '<rootfiles><rootfile full-path="content.opf" media-type="application/oebps-package+xml"/></rootfiles></container>')


def chapter(c):
    parts = [f'<html xmlns="http://www.w3.org/1999/xhtml">\n<head><title>t</title></head>\n<body>\n<h1>Chapter {c}</h1>\n']
    n, p = len(parts[0]), 0
    while n < size:
        p += 1
        s = (f'<p>[C{c:03d} P{p:04d}] The quick brown fox jumps over the lazy dog while {c * 1000 + p} small boats drift '
             f'past the old stone harbour and nobody on shore says a word about it.</p>\n')
        parts.append(s)
        n += len(s)
    return ''.join(parts) + '</body>\n</html>\n'


ids = range(1, chapters + 1)
title = name.upper()
opf = (f'<?xml version="1.0" encoding="utf-8"?><package xmlns="http://www.idpf.org/2007/opf" version="2.0" unique-identifier="id">'
       f'<metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:identifier id="id">{name}</dc:identifier><dc:title>{title}</dc:title>'
       '<dc:language>en</dc:language></metadata><manifest><item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>'
       + ''.join(f'<item id="c{i}" href="c{i}.xhtml" media-type="application/xhtml+xml"/>' for i in ids)
       + '</manifest><spine toc="ncx">' + ''.join(f'<itemref idref="c{i}"/>' for i in ids) + '</spine></package>')
ncx = (f'<?xml version="1.0" encoding="utf-8"?><ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1"><head/>'
       f'<docTitle><text>{title}</text></docTitle><navMap>'
       + ''.join(f'<navPoint id="n{i}" playOrder="{i}"><navLabel><text>Chapter {i}</text></navLabel><content src="c{i}.xhtml"/></navPoint>' for i in ids)
       + '</navMap></ncx>')
total = 0
with zipfile.ZipFile(os.path.join(out, name + '.epub'), 'w') as z:
    def add(path, data, method=zipfile.ZIP_DEFLATED):
        info = zipfile.ZipInfo(path, (2026, 1, 1, 0, 0, 0))
        info.compress_type = method
        z.writestr(info, data)
    add('mimetype', 'application/epub+zip', zipfile.ZIP_STORED)
    add('META-INF/container.xml', CONTAINER)
    add('content.opf', opf)
    add('toc.ncx', ncx)
    for i in ids:
        body = chapter(i)
        total += len(body)
        add(f'c{i}.xhtml', body)
print(name, 'spine bytes', total, 'file bytes', os.path.getsize(os.path.join(out, name + '.epub')))

#!/usr/bin/env python3
"""Анализ журналов IsysGroup. Только стандартная библиотека Python 3."""
import argparse
import csv
from bisect import bisect_right
from html import escape
from pathlib import Path

HEADER = 'round,received_mask,ack_mask,data_ns,work_ns,cycle_ns,ok,sum'.split(',')
EDGES = [50, 100, 125, 150, 175, 200, 225, 250, 300, 400, 500, 1000]
NS = [x * 1000 for x in EDGES]
NAMES = ['Сбор данных', 'Обработка', 'Полный цикл']


class Times:
    def __init__(self):
        self.low = self.high = None
        self.total = self.over = self.count = 0
        self.bins = [0] * (len(NS) + 1)

    def add(self, value):
        if not self.count or value < self.low:
            self.low = value
        if not self.count or value > self.high:
            self.high = value
        self.total += value
        self.count += 1
        self.over += value >= 200000
        self.bins[bisect_right(NS, value)] += 1

    def summary(self):
        if not self.count:
            return 'нет успешных раундов'
        return f'{self.low/1000:.3f} / {self.total/self.count/1000:.3f} / {self.high/1000:.3f}'


def scan(path, node, n, size):
    expected = ((1 << n) - 1) ^ (1 << node)
    check = size * n * (n + 1) // 2
    times = [Times() for _ in NAMES]
    last = rows = missing = acks = bad = 0
    with path.open(encoding='utf-8-sig', newline='') as f:
        reader = csv.reader(f, strict=True)
        if next(reader, None) != HEADER:
            raise ValueError(f'{path}: неверная строка заголовков CSV')
        for row in reader:
            try:
                seq, recv, ack, data, work, cycle, ok, total = map(int, row)
            except ValueError:
                raise ValueError(f'{path}, строка {reader.line_num}: нужны 8 целых чисел')
            if seq <= last or ok not in (0, 1) or recv & ~expected or ack & ~(0 if node else expected):
                raise ValueError(f'{path}, строка {reader.line_num}: проверьте порядок узлов, маски и нумерацию')
            rows += 1
            last = seq
            missing += bin(expected ^ recv).count('1')
            if node == 0:
                acks += bin(expected ^ ack).count('1')
            if not ok:
                bad += 1
                continue
            if (recv != expected or (node == 0 and ack != expected) or total != check
                    or data < 0 or work < 0 or cycle < data + work):
                raise ValueError(f'{path}, раунд {seq}: противоречие в успешной записи. Проверьте размер блока и состав опыта')
            for metric, value in zip(times, (data, work, cycle)):
                metric.add(value)
    if not rows:
        raise ValueError(f'{path}: нет измерений')
    return last, rows, bad, missing, acks, times


def chart(times):
    labels = ['< 50'] + [f'{a} – < {b}' for a, b in zip(EDGES, EDGES[1:])] + ['≥ 1000']
    html = '<table><tr><th>Интервал, мкс</th><th>Сбор данных</th><th>Полный цикл</th></tr>'
    for i, label in enumerate(labels):
        html += ('<tr class="limit">' if i == EDGES.index(200)+1 else '<tr>') + '<td>'+escape(label)+'</td>'
        for k, color in [(0, '#087e79'), (2, '#b84b20')]:
            t = times[k]
            amount = t.bins[i]
            share = 100 * amount / t.count
            value = '&lt;0,001' if 0 < share < .001 else f'{share:.3f}'.replace('.', ',')
            html += (f'<td><div>{amount:,} ({value} %)</div>'
                     f'<div class="track"><div style="background:{color};width:{share}%"></div></div></td>')
        html += '</tr>'
    return html + '</table>'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('files', nargs='*', type=Path, help='CSV в порядке ID, начиная с координатора')
    parser.add_argument('--size', type=int, default=1024, help='Размер блока в байтах (1024 по умолчанию)')
    args = parser.parse_args()
    files = args.files or [Path(f'n{i}.csv') for i in range(3)]
    n = len(files)
    if not 2 <= n <= 10 or len({p.resolve() for p in files}) != n or not 1024 <= args.size <= 51200:
        parser.error('Укажите 2–10 разных файлов и размер блока 1024–51200 байт')
    for f in files:
        if not f.is_file():
            parser.error(f'Не найден {f}. Соберите журналы одного запуска в одной папке.')
    results = []
    for i, f in enumerate(files):
        print(f'Чтение {f}…', flush=True)
        results.append(scan(f, i, n, args.size))
    end = max(r[0] for r in results)
    lines = [f'IsysGroup   •   Узлов {n}   •   Блок {args.size} байт',
             'Время в мкс по успешным раундам — минимум / среднее / максимум.',
             'Строгий порог сбора на координаторе — менее 200 мкс.']
    sections = []
    for i, (last, rows, bad, missing, acks, times) in enumerate(results):
        good = rows - bad
        title = ('Координатор' if i == 0 else f'Клиент {i}') + f' — {files[i].name}'
        part = [f'Строк {rows}, успешных {good}, неполных {bad}, пропусков в диапазоне 1–{end}: {end-rows}',
                f'Недостающих блоков в записанных раундах: {missing} из {rows*(n-1)}']
        if not i:
            part.append(f'Недостающих подтверждений: {acks}')
        part += [f'{name}: {metric.summary()}' for name, metric in zip(NAMES, times)]
        if good:
            over = times[0].over
            part.append(f'Сбор < 200 мкс: {good-over} из {good} ({100*(good-over)/good:.5f} %). Сбор ≥ 200 мкс: {over}')
        if not i:
            verdict = ('Есть нарушения порога' if times[0].over else
                       'Недостаточно данных для подтверждения' if bad or rows != end or not good else
                       'Все записанные раунды координатора уложились в порог')
            part.append(verdict)
        lines += ['', title] + part
        sections.append('<h2>'+escape(title)+'</h2><pre>'+escape('\n'.join(part))+'</pre>'+ (chart(times) if good else ''))
    note = ('Каждый журнал рассчитан отдельно. Неполные раунды и пропуски не входят в статистику времени. '
            'Красная линия отмечает границу 200 мкс. Для полного цикла отдельный норматив не задан.')
    summary = '\n'.join(lines + ['', note])
    report = """<!doctype html><html lang="ru"><meta charset="utf-8">
<title>IsysGroup — результаты обмена</title>
<style>body{max-width:950px;margin:2em auto;padding:0 16px;font:16px/1.5 system-ui;color:#172f46}
pre{white-space:pre-wrap;background:#f0f5f7;padding:15px;font:inherit}
table{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums}
td,th{padding:5px;text-align:left}td+td{width:40%}th{background:#e8eff4}
.track{background:#edf1f3}.track div{height:9px}.limit{border-top:2px solid #c23e23}
h2{margin-top:2em}@media print{h2{break-before:page}tr{break-inside:avoid}}</style>"""
    report += '<h1>'+escape(lines[0])+'</h1><p>'+escape(' '.join(lines[1:3])+' '+note)+'</p>'
    out = Path('results')
    i = 1
    while out.exists():
        i += 1
        out = Path(f'results_{i}')
    out.mkdir()
    (out/'stats.txt').write_text(summary+'\n', encoding='utf-8')
    (out/'charts.html').write_text(report+''.join(sections)+'</html>', encoding='utf-8')
    print(summary)
    print(f'Сохранено в {out.resolve()} — stats.txt и charts.html')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, csv.Error) as error:
        raise SystemExit(f'Ошибка: {error}')


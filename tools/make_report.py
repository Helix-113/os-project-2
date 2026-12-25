#!/usr/bin/env python3
"""Fill the machine-dependent parts of report/report.html from the files in this
directory, so the numbers in the report always come from the machine it is run on.

    python3 tools/make_report.py --host "ASUS Q530VJ"

Only the text between <!--BEGIN:env--> / <!--END:env--> and
<!--BEGIN:results--> / <!--END:results--> is rewritten; the rest of the report is
left alone. Needs results.csv (make bench) and, optionally, benchmark_pressure/summary.csv.
"""
import argparse, csv, os, platform, re, statistics as st, subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

def sh(cmd):
    try:
        return subprocess.run(cmd, shell=True, capture_output=True, text=True, timeout=20, cwd=ROOT).stdout.strip()
    except Exception:
        return ''

def environment(host):
    cpu = next((l.split(':', 1)[1].strip() for l in open('/proc/cpuinfo') if l.startswith('model name')), 'نامشخص')
    cores = len(os.sched_getaffinity(0))
    mem_kb = int(next(l.split()[1] for l in open('/proc/meminfo') if l.startswith('MemTotal')))
    distro = next((l.split('=', 1)[1].strip().strip('"') for l in open('/etc/os-release') if l.startswith('PRETTY_NAME')), 'Linux')
    vm = sh('systemd-detect-virt --vm 2>/dev/null')
    container = sh('systemd-detect-virt --container 2>/dev/null')
    if not vm or vm == 'none':
        vm = (sh('cat /sys/class/dmi/id/sys_vendor 2>/dev/null') + ' ' + sh('cat /sys/class/dmi/id/product_name 2>/dev/null')).strip()
    virt = ''
    if vm and vm != 'none':
        virt = f'ماشین مجازی: {vm}'
    if container and container != 'none':
        virt += ('، ' if virt else '') + f'کانتینر: {container}'
    cc = (sh('cc --version | head -n 1') or 'cc')
    parts = []
    if host:
        parts.append(f'میزبان: لپ‌تاپ {host}')
    parts.append(f'سیستم‌عامل: {distro}' + (f' ({virt})' if virt else ''))
    parts.append(f'هستهٔ لینوکس {platform.release()}')
    parts.append(f'پردازنده: {cpu}، {cores} هستهٔ منطقی در دسترس')
    parts.append(f'حافظه: {mem_kb / 1048576:.1f} گیگابایت')
    parts.append(f'کامپایلر: {cc}، با پرچم‌های -std=c11 -O2 -g -Wall -Wextra -Wpedantic')
    return '<br>\n'.join(parts), cores

def median(xs): return st.median(xs)

def load_results():
    rows = list(csv.DictReader(open(ROOT / 'results.csv')))
    groups = {}
    for r in rows:
        groups.setdefault((int(r['servers']), int(r['workers'])), []).append(r)
    return rows, groups

def direct_rss():
    # started through sh so the figure is not inflated by the python launcher's own high-water mark
    out = sh('./bin/collector 10 4 256 20000 0 123 0 2>/dev/null | grep ^SUMMARY')
    m = re.search(r'rss_kb=(\d+)', out)
    return int(m.group(1)) if m else None

def results_html(cores):
    rows, g = load_results()
    first = rows[0]
    t = {k: median([float(r['seconds']) for r in v]) for k, v in g.items()}
    s4 = {n: t[n, 1] / t[n, 4] for n in (1, 10)}
    lines = []
    lines.append(f'<p>شرایط ثابت در همهٔ اجراها: {first["records_per_server"]} رکورد برای هر سرور، ظرفیت صف {first["capacity"]}، '
                 f'seed = {first["seed"]}، DELAY_US = {first["delay_us"]}، WORK_US = 0، هر حالت سه بار اجرا شد و میانه را آورده‌ایم '
                 '(فایل خام: results.csv).</p>')
    lines.append('<table class="grid"><tr><th>سرور</th><th>نخ پردازش</th><th>زمان (ms)</th><th>رکورد بر ثانیه</th><th>CPU٪</th><th>RSS (KB)</th><th>S<sub>4</sub></th></tr>')
    for (n, w) in sorted(g):
        v = g[n, w]
        sp = f'{s4[n]:.2f}' if w == 4 else ''
        lines.append('<tr><td>{}</td><td>{}</td><td>{:.1f}</td><td>{:,.0f}</td><td>{:.0f}</td><td>{}</td><td>{}</td></tr>'.format(
            n, w, 1000 * median([float(r['seconds']) for r in v]),
            median([float(r['throughput']) for r in v]), median([float(r['cpu_percent']) for r in v]),
            int(median([int(r['peak_rss_kb']) for r in v])), sp))
    lines.append('</table>')
    rss_vals = {int(r['peak_rss_kb']) for r in rows}
    note = ''
    if len(rss_vals) == 1:
        d = direct_rss()
        note = (f' ستون RSS در همهٔ ردیف‌ها یکسان است، چون <code>ru_maxrss</code> از فرایندی که برنامه را راه می‌اندازد (اینجا پایتون) به ارث می‌رسد '
                f'و عدد مصرف خود collector نیست' + (f'؛ وقتی همان برنامه از شل اجرا شد بیشینهٔ RSS برابر {d} KB بود.' if d else '.'))
    a1 = 'کمتر' if s4[1] < 1 else 'بیشتر'
    txt = (f'<p>با یک سرور، چهار نخ پردازش نسبت به یک نخ <b>{a1}</b> سرعت داد (S<sub>4</sub> = <span dir="ltr">{s4[1]:.2f}</span>). '
           'همهٔ رکوردها از یک اتصال و یک نخ دریافت می‌آیند و هر چهار نخ پردازش برای قفل صف و قفل همان یک سرور رقابت می‌کنند. '
           'کار هر رکورد از هزینهٔ بیدار کردن نخ و تعویض زمینه کمتر است، پس نخ‌های اضافه بیشتر منتظر می‌مانند.')
    if s4[10] >= 1.05:
        txt += (f' با ۱۰ سرور S<sub>4</sub> = <span dir="ltr">{s4[10]:.2f}</span> شد؛ رکوردهای سرورهای مختلف تا حدی واقعاً هم‌زمان پردازش می‌شوند. '
                f'تا ۴ برابر نشد چون ماشین {cores} هستهٔ منطقی دارد، نخ‌های دریافت، تولیدکننده‌ها و فرایند ثبت هشدار هم CPU می‌خواهند و قفل صف هنوز نقطهٔ مشترک است.')
    else:
        txt += (f' با ۱۰ سرور هم S<sub>4</sub> = <span dir="ltr">{s4[10]:.2f}</span> شد؛ روی این ماشین ({cores} هستهٔ منطقی) سربار قفل صف و تعویض زمینه '
                'تقریباً همهٔ سود هم‌زمانی را می‌خورد.')
    txt += ' CPU٪ بالاتر از ۱۰۰ یعنی بیش از یک هسته هم‌زمان مصرف شده است.' + note + '</p>'
    lines.append(txt)
    p = ROOT / 'benchmark_pressure' / 'summary.csv'
    if p.exists():
        sm = [r for r in csv.DictReader(open(p)) if r['servers'] == '10' and r['workers'] == '4']
        by = {int(r['capacity']): float(r['median_throughput']) for r in sm}
        if {1, 16, 256} <= set(by):
            lines.append(f'<p>آزمایش جداگانه برای اثر ظرفیت (۱۰ سرور، ۴ نخ، ۵۰ هزار رکورد برای هر سرور، benchmark_extended.py): '
                         f'با ظرفیت ۱ حدود {by[1]:,.0f} رکورد بر ثانیه، با ۱۶ حدود {by[16]:,.0f} و با ۲۵۶ حدود {by[256]:,.0f}. '
                         'ظرفیت کوچک یعنی تقریباً هر رکورد باید دست‌به‌دست شود و یک نخ را بیدار کند، برای همین بسیار کندتر است.</p>')
    return '\n'.join(lines)

def replace(html, name, body):
    pat = re.compile(rf'(<!--BEGIN:{name}-->)(.*?)(<!--END:{name}-->)', re.S)
    if not pat.search(html):
        raise SystemExit(f'marker {name} not found in report.html')
    return pat.sub(lambda m: m.group(1) + '\n' + body + '\n' + m.group(3), html)

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--host', default='', help='model of the physical laptop, e.g. "ASUS Q530VJ" (cannot be detected from inside a VM)')
    ap.add_argument('--report', default=str(ROOT / 'report' / 'report.html'))
    a = ap.parse_args()
    env, cores = environment(a.host)
    path = Path(a.report)
    html = path.read_text(encoding='utf-8')
    html = replace(html, 'env', f'<p>{env}</p>')
    html = replace(html, 'results', results_html(cores))
    path.write_text(html, encoding='utf-8')
    print(f'updated {path}')

if __name__ == '__main__':
    main()

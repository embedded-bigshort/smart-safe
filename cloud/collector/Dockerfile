# 금고 전체 디버그 모드 수집기 — safe/01/debug → VictoriaMetrics (collector.py 머리 주석)
FROM python:3.11-alpine

WORKDIR /app

COPY requirements.txt .
RUN pip install --no-cache-dir -r requirements.txt

COPY collector.py ./

CMD ["python", "-u", "collector.py"]

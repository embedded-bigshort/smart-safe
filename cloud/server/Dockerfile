FROM python:3.11-alpine

WORKDIR /app

COPY requirements.txt .
RUN pip install --no-cache-dir -r requirements.txt

COPY server.py safe_link.py ./

EXPOSE 8000

CMD ["python", "server.py"]

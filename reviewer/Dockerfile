FROM python:3.12-slim
WORKDIR /app
COPY requirements.txt .
RUN pip install --no-cache-dir -r requirements.txt
COPY review_night.py sleep_stages.py .
COPY stage_config.json .
ENTRYPOINT ["python", "review_night.py"]

FROM python:3.12-slim
WORKDIR /app
COPY requirements.txt .
RUN pip install --no-cache-dir -r requirements.txt
COPY . .
RUN useradd -m web && mkdir -p data && chown web data
USER web
EXPOSE 8088
# AMDWEB_TRUSTED_PROXY: the address of a reverse proxy in front of the site, so the limits see each visitor's own address
CMD ["sh", "-c", "exec waitress-serve --listen=${AMDWEB_LISTEN:-0.0.0.0:8088} --threads=4 ${AMDWEB_TRUSTED_PROXY:+--trusted-proxy=$AMDWEB_TRUSTED_PROXY --trusted-proxy-headers=x-forwarded-for} app:app"]

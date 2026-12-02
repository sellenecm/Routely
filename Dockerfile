FROM gcc:13 AS build
WORKDIR /app
COPY main.cpp .
RUN g++ -std=c++17 -O2 -pthread -static-libstdc++ -static-libgcc main.cpp -o airtravel
RUN mkdir data && cd data && for f in airlines airports routes; do curl -fsSLO https://raw.githubusercontent.com/jpatokal/openflights/master/data/$f.dat; done

FROM debian:bookworm-slim
WORKDIR /app
COPY --from=build /app/airtravel .
COPY main.cpp .
COPY --from=build /app/data ./data
ENV PORT=8080
EXPOSE 8080
CMD ["./airtravel"]

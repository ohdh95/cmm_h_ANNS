# DEEP180M IV-C

공식 DEEP1B의 첫 1억 8천만 float32 벡터로 세 레이아웃을 만들고 해당 부분집합의 GT를 계산했다.
각 레이아웃의 그래프와 PQ를 한 번 적재했다. L=300에서 첫 120쿼리로 스모크를 수행하고, 장치 캐시를 초기화한 뒤 8개 L을 각각 10,000쿼리로 측정했다.

- starling L=300 latency_reduction_pct 18.99% (기존 19.03%)
- starling L=300 nand_reduction_pct 19.98% (기존 20.30%)
- margo L=300 latency_reduction_pct 23.12% (기존 22.72%)
- margo L=300 nand_reduction_pct 24.10% (기존 24.22%)
- mean_latency_ms에서 MARGO가 Starling보다 낮은 L은 50, 100, 150, 200, 250, 300, 350, 400이다.
- demand_nand_reads에서 MARGO가 Starling보다 낮은 L은 50, 100, 150, 200, 250, 300, 350, 400이다.

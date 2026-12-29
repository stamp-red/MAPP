[![Read Paper I — How Much of a Log Must a Counter Remember?](../art/I.webp)](../Papers/STAMP-I-Log-Retention.pdf)

[Mathematical foundations](../README.md) · [MAPP](../../README.md)

# I · How Much of a Log Must a Counter Remember?

[Read the full paper (43 pages)](../Papers/STAMP-I-Log-Retention.pdf) · [Download PDF](https://raw.githubusercontent.com/stamp-red/MAPP/main/research/Papers/STAMP-I-Log-Retention.pdf) · [Open the proof audit](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf) · 87 indexed results

Each row links a statement to its internal review note. The table shows printed page numbers. If GitHub opens at the cover, download the PDF. For the paper, add two to the printed page to get the PDF page. Audit page numbers match the PDF.

## Chapters

[1](#1-a-retention-contract "1. A retention contract") · [2](#2-filtering-before-and-after-eviction "2. Filtering before and after eviction") · [3](#3-the-minimum-online-state "3. The minimum online state") · [4](#4-counting-distinguishable-histories "4. Counting distinguishable histories") · [5](#5-counting-with-a-unit-blank "5. Counting with a unit blank") · [6](#6-growth-for-arbitrary-integer-charges "6. Growth for arbitrary integer charges") · [7](#7-how-the-question-changes-the-memory "7. How the question changes the memory") · [8](#8-several-counts-on-the-same-records "8. Several counts on the same records") · [9](#9-weighted-records-and-nonlinear-answers "9. Weighted records and nonlinear answers") · [10](#10-deterministic-additive-error "10. Deterministic additive error") · [11](#11-randomness-and-the-time-of-the-guarantee "11. Randomness and the time of the guarantee") · [12](#12-joining-independently-summarized-blocks "12. Joining independently summarized blocks") · [13](#13-new-questions-capacity-changes-and-edits "13. New questions, capacity changes and edits") · [14](#14-what-the-state-count-buys "14. What the state count buys")

### 1. A retention contract

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Lemma 1.2** · Suffix law | [1](../Papers/STAMP-I-Log-Retention.pdf#page=3 "Lemma 1.2 · PDF page 3") | [4](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=4 "Lemma 1.2 · Audit page 4") |
| **Proposition 1.3** · Exact criterion for joining reduced words | [2](../Papers/STAMP-I-Log-Retention.pdf#page=4 "Proposition 1.3 · PDF page 4") | [4](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=4 "Proposition 1.3 · Audit page 4") |
| **Theorem 1.4** · Universal criterion for the word operation | [2](../Papers/STAMP-I-Log-Retention.pdf#page=4 "Theorem 1.4 · PDF page 4") | [4](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=4 "Theorem 1.4 · Audit page 4") |
| **Corollary 1.5** · The weaker count condition | [2](../Papers/STAMP-I-Log-Retention.pdf#page=4 "Corollary 1.5 · PDF page 4") | [4](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=4 "Corollary 1.5 · Audit page 4") |

### 2. Filtering before and after eviction

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Proposition 2.1** · A suffix inclusion and an equality test | [4](../Papers/STAMP-I-Log-Retention.pdf#page=6 "Proposition 2.1 · PDF page 6") | [4](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=4 "Proposition 2.1 · Audit page 4") |
| **Theorem 2.2** · Total discrepancy across budgets | [4](../Papers/STAMP-I-Log-Retention.pdf#page=6 "Theorem 2.2 · PDF page 6") | [5](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=5 "Theorem 2.2 · Audit page 5") |
| **Proposition 2.3** · Largest possible count change | [4](../Papers/STAMP-I-Log-Retention.pdf#page=6 "Proposition 2.3 · PDF page 6") | [5](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=5 "Proposition 2.3 · Audit page 5") |
| **Proposition 2.4** · Feasibility on a prescribed collection | [4](../Papers/STAMP-I-Log-Retention.pdf#page=6 "Proposition 2.4 · PDF page 6") | [5](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=5 "Proposition 2.4 · Audit page 5") |

### 3. The minimum online state

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Lemma 3.1** · Minimality by continuation | [5](../Papers/STAMP-I-Log-Retention.pdf#page=7 "Lemma 3.1 · PDF page 7") | [5](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=5 "Lemma 3.1 · Audit page 5") |
| **Theorem 3.2** · Exact profile criterion | [6](../Papers/STAMP-I-Log-Retention.pdf#page=8 "Theorem 3.2 · PDF page 8") | [5](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=5 "Theorem 3.2 · Audit page 5") |
| **Proposition 3.3** · Update without reconstructing a queue | [6](../Papers/STAMP-I-Log-Retention.pdf#page=8 "Proposition 3.3 · PDF page 8") | [6](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=6 "Proposition 3.3 · Audit page 6") |
| **Theorem 3.4** · Shortest distinguishing length and exact reset | [6](../Papers/STAMP-I-Log-Retention.pdf#page=8 "Theorem 3.4 · PDF page 8") | [6](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=6 "Theorem 3.4 · Audit page 6") |
| **Corollary 3.5** · Sharp turn bounds | [7](../Papers/STAMP-I-Log-Retention.pdf#page=9 "Corollary 3.5 · PDF page 9") | [6](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=6 "Corollary 3.5 · Audit page 6") |
| **Proposition 3.6** · Selecting cuts | [7](../Papers/STAMP-I-Log-Retention.pdf#page=9 "Proposition 3.6 · PDF page 9") | [6](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=6 "Proposition 3.6 · Audit page 6") |
| **Proposition 3.7** · Monotonicity under an enlarged type set | [7](../Papers/STAMP-I-Log-Retention.pdf#page=9 "Proposition 3.7 · PDF page 9") | [6](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=6 "Proposition 3.7 · Audit page 6") |

### 4. Counting distinguishable histories

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Lemma 4.1** · One occurrence per interval | [7](../Papers/STAMP-I-Log-Retention.pdf#page=9 "Lemma 4.1 · PDF page 9") | [7](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=7 "Lemma 4.1 · Audit page 7") |
| **Lemma 4.2** · Realization by gaps | [8](../Papers/STAMP-I-Log-Retention.pdf#page=10 "Lemma 4.2 · PDF page 10") | [7](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=7 "Lemma 4.2 · Audit page 7") |
| **Theorem 4.3** · Interval recurrence | [8](../Papers/STAMP-I-Log-Retention.pdf#page=10 "Theorem 4.3 · PDF page 10") | [7](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=7 "Theorem 4.3 · Audit page 7") |
| **Lemma 4.4** · Translation of indistinguishable ages | [8](../Papers/STAMP-I-Log-Retention.pdf#page=10 "Lemma 4.4 · PDF page 10") | [7](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=7 "Lemma 4.4 · Audit page 7") |
| **Theorem 4.5** · Counting by the last occupied interval | [8](../Papers/STAMP-I-Log-Retention.pdf#page=10 "Theorem 4.5 · PDF page 10") | [7](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=7 "Theorem 4.5 · Audit page 7") |
| **Corollary 4.6** · Finite arithmetic cost | [9](../Papers/STAMP-I-Log-Retention.pdf#page=11 "Corollary 4.6 · PDF page 11") | [8](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=8 "Corollary 4.6 · Audit page 8") |
| **Proposition 4.7** · Refinement of the concrete queue machine | [9](../Papers/STAMP-I-Log-Retention.pdf#page=11 "Proposition 4.7 · PDF page 11") | [8](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=8 "Proposition 4.7 · Audit page 8") |

### 5. Counting with a unit blank

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Theorem 5.1** · Cheapest representatives and a unique parsing | [10](../Papers/STAMP-I-Log-Retention.pdf#page=12 "Theorem 5.1 · PDF page 12") | [8](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=8 "Theorem 5.1 · Audit page 8") |
| **Proposition 5.2** · The fibre of a displayed vector | [11](../Papers/STAMP-I-Log-Retention.pdf#page=13 "Proposition 5.2 · PDF page 13") | [8](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=8 "Proposition 5.2 · Audit page 8") |
| **Proposition 5.3** · Ranking and inversion | [11](../Papers/STAMP-I-Log-Retention.pdf#page=13 "Proposition 5.3 · PDF page 13") | [8](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=8 "Proposition 5.3 · Audit page 8") |
| **Lemma 5.4** · A positive simple pole | [12](../Papers/STAMP-I-Log-Retention.pdf#page=14 "Lemma 5.4 · PDF page 14") | [9](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=9 "Lemma 5.4 · Audit page 9") |
| **Theorem 5.5** · Growth rate and leading constant | [12](../Papers/STAMP-I-Log-Retention.pdf#page=14 "Theorem 5.5 · PDF page 14") | [9](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=9 "Theorem 5.5 · Audit page 9") |
| **Proposition 5.6** · Entropy per unit of charge | [12](../Papers/STAMP-I-Log-Retention.pdf#page=14 "Proposition 5.6 · PDF page 14") | [9](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=9 "Proposition 5.6 · Audit page 9") |
| **Theorem 5.7** · Tile counts under uniform state sampling | [12](../Papers/STAMP-I-Log-Retention.pdf#page=14 "Theorem 5.7 · PDF page 14") | [9](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=9 "Theorem 5.7 · Audit page 9") |

### 6. Growth for arbitrary integer charges

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Lemma 6.1** · Normalization and conductor | [13](../Papers/STAMP-I-Log-Retention.pdf#page=15 "Lemma 6.1 · PDF page 15") | [9](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=9 "Lemma 6.1 · Audit page 9") |
| **Lemma 6.2** · Exact ages and rational gap series | [14](../Papers/STAMP-I-Log-Retention.pdf#page=16 "Lemma 6.2 · PDF page 16") | [10](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=10 "Lemma 6.2 · Audit page 10") |
| **Lemma 6.3** · The boundary sequence | [14](../Papers/STAMP-I-Log-Retention.pdf#page=16 "Lemma 6.3 · PDF page 16") | [10](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=10 "Lemma 6.3 · Audit page 10") |
| **Theorem 6.4** · Rational state enumeration for every alphabet | [15](../Papers/STAMP-I-Log-Retention.pdf#page=17 "Theorem 6.4 · PDF page 17") | [10](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=10 "Theorem 6.4 · Audit page 10") |
| **Theorem 6.5** · Growth trichotomy | [15](../Papers/STAMP-I-Log-Retention.pdf#page=17 "Theorem 6.5 · PDF page 17") | [10](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=10 "Theorem 6.5 · Audit page 10") |
| **Theorem 6.6** · Exact-age loss criterion | [15](../Papers/STAMP-I-Log-Retention.pdf#page=17 "Theorem 6.6 · PDF page 17") | [10](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=10 "Theorem 6.6 · Audit page 10") |
| **Theorem 6.7** · Alphabet enlargement and equality of rates | [16](../Papers/STAMP-I-Log-Retention.pdf#page=18 "Theorem 6.7 · PDF page 18") | [11](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=11 "Theorem 6.7 · Audit page 11") |

### 7. How the question changes the memory

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Theorem 7.1** · Shortest deciding prefix | [17](../Papers/STAMP-I-Log-Retention.pdf#page=19 "Theorem 7.1 · PDF page 19") | [11](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=11 "Theorem 7.1 · Audit page 11") |
| **Theorem 7.2** · Plateau and change-point formulas | [18](../Papers/STAMP-I-Log-Retention.pdf#page=20 "Theorem 7.2 · PDF page 20") | [11](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=11 "Theorem 7.2 · Audit page 11") |
| **Corollary 7.3** · Marginal cost of an extra distinction | [18](../Papers/STAMP-I-Log-Retention.pdf#page=20 "Corollary 7.3 · PDF page 20") | [11](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=11 "Corollary 7.3 · Audit page 11") |
| **Proposition 7.4** · Two exact state counts | [18](../Papers/STAMP-I-Log-Retention.pdf#page=20 "Proposition 7.4 · PDF page 20") | [11](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=11 "Proposition 7.4 · Audit page 11") |
| **Lemma 7.5** · Ages realizing the capped quotient | [18](../Papers/STAMP-I-Log-Retention.pdf#page=20 "Lemma 7.5 · PDF page 20") | [12](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=12 "Lemma 7.5 · Audit page 12") |
| **Lemma 7.6** · Finite tail estimate | [19](../Papers/STAMP-I-Log-Retention.pdf#page=21 "Lemma 7.6 · PDF page 21") | [12](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=12 "Lemma 7.6 · Audit page 12") |
| **Theorem 7.7** · Memory regimes for the cap | [19](../Papers/STAMP-I-Log-Retention.pdf#page=21 "Theorem 7.7 · PDF page 21") | [12](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=12 "Theorem 7.7 · Audit page 12") |
| **Corollary 7.8** · When the bit saving disappears | [20](../Papers/STAMP-I-Log-Retention.pdf#page=22 "Corollary 7.8 · PDF page 22") | [12](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=12 "Corollary 7.8 · Audit page 12") |

### 8. Several counts on the same records

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Proposition 8.1** · Distinct residual functions | [20](../Papers/STAMP-I-Log-Retention.pdf#page=22 "Proposition 8.1 · PDF page 22") | [12](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=12 "Proposition 8.1 · Audit page 12") |
| **Theorem 8.2** · Joint minimality and realizability | [21](../Papers/STAMP-I-Log-Retention.pdf#page=23 "Theorem 8.2 · PDF page 23") | [13](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=13 "Theorem 8.2 · Audit page 13") |
| **Theorem 8.3** · Projected-label recurrence | [21](../Papers/STAMP-I-Log-Retention.pdf#page=23 "Theorem 8.3 · PDF page 23") | [13](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=13 "Theorem 8.3 · Audit page 13") |
| **Proposition 8.4** · Two attributes at arbitrary caps | [22](../Papers/STAMP-I-Log-Retention.pdf#page=24 "Proposition 8.4 · PDF page 24") | [13](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=13 "Proposition 8.4 · Audit page 13") |
| **Theorem 8.5** · Binomial expansion and leading constant | [22](../Papers/STAMP-I-Log-Retention.pdf#page=24 "Theorem 8.5 · PDF page 24") | [13](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=13 "Theorem 8.5 · Audit page 13") |
| **Theorem 8.6** · Maximum weight of a triangular subset | [23](../Papers/STAMP-I-Log-Retention.pdf#page=25 "Theorem 8.6 · PDF page 25") | [13](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=13 "Theorem 8.6 · Audit page 13") |
| **Proposition 8.7** · Incidence graph formulation | [23](../Papers/STAMP-I-Log-Retention.pdf#page=25 "Proposition 8.7 · PDF page 25") | [14](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=14 "Proposition 8.7 · Audit page 14") |
| **Theorem 8.8** · Three levels of independence | [23](../Papers/STAMP-I-Log-Retention.pdf#page=25 "Theorem 8.8 · PDF page 25") | [14](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=14 "Theorem 8.8 · Audit page 14") |

### 9. Weighted records and nonlinear answers

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Theorem 9.1** · Continuation tables for a general readout | [24](../Papers/STAMP-I-Log-Retention.pdf#page=26 "Theorem 9.1 · PDF page 26") | [14](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=14 "Theorem 9.1 · Audit page 14") |
| **Theorem 9.2** · Exact caps at residual capacities | [25](../Papers/STAMP-I-Log-Retention.pdf#page=27 "Theorem 9.2 · PDF page 27") | [14](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=14 "Theorem 9.2 · Audit page 14") |
| **Proposition 9.3** · An exact counting algorithm for capped profiles | [25](../Papers/STAMP-I-Log-Retention.pdf#page=27 "Proposition 9.3 · PDF page 27") | [14](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=14 "Proposition 9.3 · Audit page 14") |
| **Theorem 9.4** · Polynomial state bound for fixed caps | [25](../Papers/STAMP-I-Log-Retention.pdf#page=27 "Theorem 9.4 · PDF page 27") | [15](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=15 "Theorem 9.4 · Audit page 15") |
| **Proposition 9.5** · Attainable breakpoints | [26](../Papers/STAMP-I-Log-Retention.pdf#page=28 "Proposition 9.5 · PDF page 28") | [15](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=15 "Proposition 9.5 · Audit page 15") |

### 10. Deterministic additive error

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Lemma 10.1** · Compatibility under common continuations | [26](../Papers/STAMP-I-Log-Retention.pdf#page=28 "Lemma 10.1 · PDF page 28") | [15](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=15 "Lemma 10.1 · Audit page 15") |
| **Theorem 10.2** · Closed covers | [27](../Papers/STAMP-I-Log-Retention.pdf#page=29 "Theorem 10.2 · PDF page 29") | [15](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=15 "Theorem 10.2 · Audit page 15") |
| **Proposition 10.3** · Merging two specified histories | [27](../Papers/STAMP-I-Log-Retention.pdf#page=29 "Proposition 10.3 · PDF page 29") | [15](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=15 "Proposition 10.3 · Audit page 15") |
| **Lemma 10.4** · Interpolation between two rounded totals | [27](../Papers/STAMP-I-Log-Retention.pdf#page=29 "Lemma 10.4 · PDF page 29") | [16](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=16 "Lemma 10.4 · Audit page 16") |
| **Theorem 10.5** · Packing and unconstrained covering | [27](../Papers/STAMP-I-Log-Retention.pdf#page=29 "Theorem 10.5 · PDF page 29") | [16](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=16 "Theorem 10.5 · Audit page 16") |
| **Proposition 10.6** · A strict obstruction to updating a minimum cover | [28](../Papers/STAMP-I-Log-Retention.pdf#page=30 "Proposition 10.6 · PDF page 30") | [16](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=16 "Proposition 10.6 · Audit page 16") |
| **Theorem 10.7** · The unary trajectory bound and its equality cases | [28](../Papers/STAMP-I-Log-Retention.pdf#page=30 "Theorem 10.7 · PDF page 30") | [16](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=16 "Theorem 10.7 · Audit page 16") |
| **Theorem 10.8** · A finite phase and carry realization | [28](../Papers/STAMP-I-Log-Retention.pdf#page=30 "Theorem 10.8 · PDF page 30") | [16](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=16 "Theorem 10.8 · Audit page 16") |
| **Corollary 10.9** · Memory scales | [29](../Papers/STAMP-I-Log-Retention.pdf#page=31 "Corollary 10.9 · PDF page 31") | [16](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=16 "Corollary 10.9 · Audit page 16") |

### 11. Randomness and the time of the guarantee

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Lemma 11.1** · One recoverable bit | [30](../Papers/STAMP-I-Log-Retention.pdf#page=32 "Lemma 11.1 · PDF page 32") | [17](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=17 "Lemma 11.1 · Audit page 17") |
| **Theorem 11.2** · Pointwise information bound | [30](../Papers/STAMP-I-Log-Retention.pdf#page=32 "Theorem 11.2 · PDF page 32") | [17](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=17 "Theorem 11.2 · Audit page 17") |
| **Lemma 11.3** · A tail estimate with a common scale | [30](../Papers/STAMP-I-Log-Retention.pdf#page=32 "Lemma 11.3 · PDF page 32") | [17](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=17 "Lemma 11.3 · Audit page 17") |
| **Theorem 11.4** · Compressed random subsequence | [31](../Papers/STAMP-I-Log-Retention.pdf#page=33 "Theorem 11.4 · PDF page 33") | [17](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=17 "Theorem 11.4 · Audit page 17") |
| **Corollary 11.5** · Pointwise order and finite duration | [31](../Papers/STAMP-I-Log-Retention.pdf#page=33 "Corollary 11.5 · PDF page 33") | [17](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=17 "Corollary 11.5 · Audit page 17") |
| **Theorem 11.6** · Positive uniform survival | [31](../Papers/STAMP-I-Log-Retention.pdf#page=33 "Theorem 11.6 · PDF page 33") | [18](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=18 "Theorem 11.6 · Audit page 18") |
| **Corollary 11.7** · Finite obstruction on a specified machine | [32](../Papers/STAMP-I-Log-Retention.pdf#page=34 "Corollary 11.7 · PDF page 34") | [18](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=18 "Corollary 11.7 · Audit page 18") |

### 12. Joining independently summarized blocks

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Theorem 12.1** · The minimum block summary | [33](../Papers/STAMP-I-Log-Retention.pdf#page=35 "Theorem 12.1 · PDF page 35") | [18](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=18 "Theorem 12.1 · Audit page 18") |
| **Theorem 12.2** · Exact number for the full retained word | [33](../Papers/STAMP-I-Log-Retention.pdf#page=35 "Theorem 12.2 · PDF page 35") | [18](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=18 "Theorem 12.2 · Audit page 18") |
| **Theorem 12.3** · A two-sided state criterion for counts | [33](../Papers/STAMP-I-Log-Retention.pdf#page=35 "Theorem 12.3 · PDF page 35") | [18](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=18 "Theorem 12.3 · Audit page 18") |
| **Corollary 12.4** · Universal bounds on block memory | [34](../Papers/STAMP-I-Log-Retention.pdf#page=36 "Corollary 12.4 · PDF page 36") | [19](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=19 "Corollary 12.4 · Audit page 19") |
| **Proposition 12.5** · Multiplication without access to the original blocks | [34](../Papers/STAMP-I-Log-Retention.pdf#page=36 "Proposition 12.5 · PDF page 36") | [19](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=19 "Proposition 12.5 · Audit page 19") |
| **Theorem 12.6** · Counting ordered block summaries | [34](../Papers/STAMP-I-Log-Retention.pdf#page=36 "Theorem 12.6 · PDF page 36") | [19](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=19 "Theorem 12.6 · Audit page 19") |
| **Corollary 12.7** · One additional bit suffices in the unit-blank case | [34](../Papers/STAMP-I-Log-Retention.pdf#page=36 "Corollary 12.7 · PDF page 36") | [19](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=19 "Corollary 12.7 · Audit page 19") |

### 13. New questions, capacity changes and edits

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Proposition 13.1** · What a late choice requires | [35](../Papers/STAMP-I-Log-Retention.pdf#page=37 "Proposition 13.1 · PDF page 37") | [19](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=19 "Proposition 13.1 · Audit page 19") |
| **Corollary 13.2** · Full unit records and the missing empty symbol | [35](../Papers/STAMP-I-Log-Retention.pdf#page=37 "Corollary 13.2 · PDF page 37") | [20](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=20 "Corollary 13.2 · Audit page 20") |
| **Proposition 13.3** · Recovering a weighted queue | [35](../Papers/STAMP-I-Log-Retention.pdf#page=37 "Proposition 13.3 · PDF page 37") | [20](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=20 "Proposition 13.3 · Audit page 20") |
| **Theorem 13.4** · A common minimum for reads and trims | [36](../Papers/STAMP-I-Log-Retention.pdf#page=38 "Theorem 13.4 · PDF page 38") | [20](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=20 "Theorem 13.4 · Audit page 20") |
| **Corollary 13.5** · Smallest menu exposing every integral cut | [36](../Papers/STAMP-I-Log-Retention.pdf#page=38 "Corollary 13.5 · PDF page 38") | [20](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=20 "Corollary 13.5 · Audit page 20") |
| **Theorem 13.6** · Minimal state under category edits | [36](../Papers/STAMP-I-Log-Retention.pdf#page=38 "Theorem 13.6 · PDF page 38") | [20](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=20 "Theorem 13.6 · Audit page 20") |

### 14. What the state count buys

| Result | Paper | Audit |
| --- | ---: | ---: |
| **Proposition 14.1** · Disjoint capped predicates with a unit blank | [37](../Papers/STAMP-I-Log-Retention.pdf#page=39 "Proposition 14.1 · PDF page 39") | [21](../Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=21 "Proposition 14.1 · Audit page 21") |

[Back to chapters](#chapters) · [Mathematical foundations](../README.md) · [MAPP](../../README.md)

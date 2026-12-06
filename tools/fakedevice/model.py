from __future__ import annotations

from dataclasses import dataclass
import math


@dataclass
class Module:
    module_id: str
    flavor_id: str
    unit_weight: float
    tolerance: float
    low_stock_threshold: int
    weight: float = 0
    state: str = "idle"
    fault: str | None = None

    @property
    def stock(self) -> int:
        return math.floor(max(0, self.weight - self.tolerance) / self.unit_weight)

    def set_stock(self, count: int) -> None:
        if count < 0:
            raise ValueError("Stock must be nonnegative")
        self.weight = count * self.unit_weight + self.tolerance if count else 0

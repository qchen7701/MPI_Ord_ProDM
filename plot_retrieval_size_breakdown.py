import matplotlib
matplotlib.use('Agg')

import matplotlib.pyplot as plt
import numpy as np

# x-axis labels
eb_labels = ['1e-1', '1e-2', '1e-3', '1e-4', '1e-5', '1e-6', '1e-7']
x = np.arange(len(eb_labels))

MB_TO_GB = 1.0 / 1024.0

# -------------------------
# Method A / Baseline
# -------------------------
a_s1 = [
    247.5 * MB_TO_GB,
    1.22,
    1.4,
    1.4,
    1.4,
    1.4,
    1.4
]

a_s2 = [
    0.0,
    74 * MB_TO_GB,
    1.48,
    3.1,
    4.8,
    5.6,
    5.6
]

a_s3 = [
    0.0,
    0.0,
    0.0,
    0.0,
    0.0,
    2.0,
    2.8
]

# -------------------------
# Method B / Ours
# -------------------------
b_s1 = [
    150.24 * MB_TO_GB,
    545.53 * MB_TO_GB,
    965.93 * MB_TO_GB,
    1.23,
    1.3,
    1.37,
    1.4
]

b_s2 = [
    97.3 * MB_TO_GB,
    751.43 * MB_TO_GB,
    1.91,
    3.27,
    4.8,
    5.51,
    5.6
]

b_s3 = [
    0.0,
    0.0,
    0.0,
    0.0,
    97 * MB_TO_GB,
    2.13,
    2.8
]

fig, axes = plt.subplots(1, 2, figsize=(14, 5), sharey=True)

# Left subplot: Method A
axes[0].bar(x, a_s1, label='Tier 1')
axes[0].bar(x, a_s2, bottom=a_s1, label='Tier 2')
axes[0].bar(x, a_s3, bottom=np.array(a_s1) + np.array(a_s2), label='Tier 3')
axes[0].set_xticks(x)
axes[0].set_xticklabels(eb_labels)
axes[0].set_xlabel('Error Bound')
axes[0].set_ylabel('Retrieved Size (GB)')
axes[0].set_title('Method A')
axes[0].grid(True, axis='y', linestyle='--', alpha=0.5)

# Right subplot: Method B
axes[1].bar(x, b_s1, label='Tier 1')
axes[1].bar(x, b_s2, bottom=b_s1, label='Tier 2')
axes[1].bar(x, b_s3, bottom=np.array(b_s1) + np.array(b_s2), label='Tier 3')
axes[1].set_xticks(x)
axes[1].set_xticklabels(eb_labels)
axes[1].set_xlabel('Error Bound')
axes[1].set_title('Method B')
axes[1].grid(True, axis='y', linestyle='--', alpha=0.5)

# Shared legend
handles, labels = axes[0].get_legend_handles_labels()
fig.legend(handles, labels, loc='upper center', ncol=3)

fig.suptitle('Retrieved Size Breakdown across Tiers', y=1.03)
plt.tight_layout()
plt.savefig('retrieval_size_breakdown.png', dpi=300, bbox_inches='tight')

import re
from os import path

from setuptools import find_packages, setup

here = path.abspath(path.dirname(__file__))

with open(path.join(here, 'README.md'), encoding='utf-8') as f:
    long_description = f.read()

with open(path.join(here, 'bladerf', '__init__.py'), encoding='utf-8') as source:
    version = re.search(r'^__version__ = "([^"]+)"$', source.read(), re.M).group(1)

setup(
    name='bladerf',
    version=version,
    description='CFFI-based Python 3 binding to libbladeRF',
    long_description=long_description,
    long_description_content_type='text/markdown',
    url='https://github.com/Nuand/bladeRF',
    author='Nuand LLC',
    author_email='bladerf@nuand.com',
    license='MIT',
    python_requires='>=3',
    classifiers=[
        'Development Status :: 5 - Production/Stable',
        'Intended Audience :: End Users/Desktop',
        'Intended Audience :: Science/Research',
        'Intended Audience :: Telecommunications Industry',
        'Topic :: Communications :: Ham Radio',
        'Topic :: Scientific/Engineering',
        'Topic :: Software Development :: Libraries :: Python Modules',
        'Programming Language :: Python :: 3',
    ],
    keywords='bladerf sdr cffi radio libbladerf',
    packages=find_packages(include=['bladerf*']),
    install_requires=['cffi>=1.12', 'aenum>=3.1.17; python_version < "3.6"'],
    extras_require={'numpy': ['numpy']},
    entry_points={
        'console_scripts': [
            'bladerf-tool=bladerf._tool:main',
        ],
    },
    project_urls={
        'Bug Reports': 'https://github.com/Nuand/bladeRF/issues',
        'Source': 'https://github.com/Nuand/bladeRF',
        'Nuand': 'https://nuand.com',
    },
)
